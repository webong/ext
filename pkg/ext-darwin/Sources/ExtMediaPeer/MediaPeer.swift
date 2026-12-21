import ExtPluginGuest
import ExtPluginPeer
import Foundation

public enum MediaKind: String, Codable, CaseIterable, Sendable {
    case video, appAudio, microphone
}

public enum MediaFormat: String, Codable, Sendable {
    case jpeg
    case floatPCM = "pcm-f32le"
    case signedPCM = "pcm-s16le"
}

public struct MediaEndpoint: Encodable, Sendable {
    public let id: String
    public let name: String
    public let kinds: [MediaKind]
    public let formats: [MediaFormat]

    public init(id: String, name: String, kinds: [MediaKind], formats: [MediaFormat]) {
        self.id = id
        self.name = name
        self.kinds = kinds
        self.formats = formats
    }
}

/// One authenticated app connection. App code registers each source after
/// obtaining native consent and calls close when its connection goes away.
public final class MediaPeer: Sendable {
    public static let contract = ContractRef(name: "ext.system.media", version: "v1")
    public static let maxSampleBytes = 262_144
    public static let maxDurationMs = 300_000
    public static let idleTimeoutMs = 2_000

    public let service: PeerService
    private let state: MediaSessions

    public init(identity: Identity, authorize: @escaping @Sendable (Call) async throws -> Void) throws {
        let state = MediaSessions()
        self.state = state
        let operations = [Operation(name: "endpoints", surface: "observation")]
            + ["open", "read", "stop"].map { Operation(name: $0, surface: "action") }
        let descriptor = Descriptor(identity: identity, contracts: [
            Contract(name: Self.contract.name, version: Self.contract.version, operations: operations),
        ])
        service = try PeerService(descriptor: descriptor, authorize: authorize) { call in
            try await state.invoke(call)
        }
    }

    /// Publishes a source whose owner approved its use and sample kinds. The
    /// approval is single-use and expires at most five minutes after publication.
    /// stop must release the native source, including when no session opened.
    public func approve(_ endpoint: MediaEndpoint,
                        stop: @escaping @Sendable () async -> Void) throws -> MediaSource {
        try state.approve(endpoint, stop: stop)
    }

    public func revoke(endpoint: String) async {
        await state.remove(endpoint: endpoint)?.stop()
    }

    public func close() async {
        service.close()
        for registration in state.close() { await registration.stop() }
    }

    deinit {
        service.close()
        let registrations = state.close()
        Task { for registration in registrations { await registration.stop() } }
    }
}

/// A producer receives no demand until a session has opened. A producer
/// should call finish if capture ends independently, including on consent
/// revocation. Delivery ends immediately and the owner's stop runs once.
public final class MediaSource: @unchecked Sendable {
    private struct Selected {
        let kinds: Set<MediaKind>
        let started: UInt64
        var nextSequence: UInt64 = 1
        var latest: [MediaKind: MediaSample] = [:]
    }

    private let lock = NSLock()
    private let formats: Set<MediaFormat>
    private let onEnd: @Sendable () -> Void
    private var selected: Selected?
    private var ended = false

    fileprivate init(formats: [MediaFormat], onEnd: @escaping @Sendable () -> Void) {
        self.formats = Set(formats)
        self.onEnd = onEnd
    }

    public func wants(_ kind: MediaKind) -> Bool {
        lock.withLock { selected?.kinds.contains(kind) == true }
    }

    /// Publishes an independent JPEG image in display orientation.
    public func video(_ jpeg: Data, width: Int, height: Int) {
        guard (1...4_096).contains(width), (1...4_096).contains(height) else { return }
        submit(.video, format: .jpeg, bytes: jpeg, width: width, height: height)
    }

    /// Publishes whole interleaved PCM frames, at the given rate and channel count.
    public func audio(_ bytes: Data, kind: MediaKind, format: MediaFormat, sampleRate: Int, channels: Int) {
        guard kind != .video, format == .floatPCM || format == .signedPCM,
              (8_000...192_000).contains(sampleRate), (1...8).contains(channels),
              bytes.count.isMultiple(of: (format == .floatPCM ? 4 : 2) * channels) else { return }
        submit(kind, format: format, bytes: bytes, sampleRate: sampleRate, channels: channels)
    }

    func discardSamples() {
        lock.withLock { selected?.latest.removeAll() }
    }

    public func finish() {
        if cancel() { onEnd() }
    }

    @discardableResult
    fileprivate func cancel() -> Bool {
        lock.withLock {
            guard !ended else { return false }
            ended = true
            selected = nil
            return true
        }
    }

    fileprivate func select(_ kinds: Set<MediaKind>, now: UInt64) -> Bool {
        lock.withLock {
            guard !ended, selected == nil else { return false }
            selected = Selected(kinds: kinds, started: now)
            return true
        }
    }

    fileprivate func read() throws -> MediaSample? {
        try lock.withLock {
            guard let current = selected else { throw mediaError("canceled", "media source ended") }
            let sample = current.latest.values.min {
                ($0.timestampUs, $0.kind.rawValue) < ($1.timestampUs, $1.kind.rawValue)
            }
            guard var sample else { return nil }
            sample.sequence = current.nextSequence
            selected?.nextSequence += 1
            selected?.latest.removeValue(forKey: sample.kind)
            return sample
        }
    }

    private func submit(_ kind: MediaKind, format: MediaFormat, bytes: Data, width: Int? = nil, height: Int? = nil,
                        sampleRate: Int? = nil, channels: Int? = nil) {
        guard formats.contains(format), !bytes.isEmpty, bytes.count <= MediaPeer.maxSampleBytes else { return }
        lock.withLock {
            guard let current = selected, current.kinds.contains(kind) else { return }
            let timestamp = (DispatchTime.now().uptimeNanoseconds - current.started) / 1_000
            selected?.latest[kind] = MediaSample(kind: kind, format: format, sequence: 0, timestampUs: timestamp,
                                                  bytes: bytes, width: width, height: height,
                                                  sampleRate: sampleRate, channels: channels)
        }
    }
}

private struct MediaSample: Encodable {
    let kind: MediaKind
    let format: MediaFormat
    var sequence: UInt64
    let timestampUs: UInt64
    let bytes: Data
    let width: Int?
    let height: Int?
    let sampleRate: Int?
    let channels: Int?
}

private final class MediaSessions: @unchecked Sendable {
    fileprivate final class Registration: @unchecked Sendable {
        let id: UUID
        let endpoint: MediaEndpoint
        let source: MediaSource
        private let release: @Sendable () async -> Void
        let expires: UInt64
        var timer: Task<Void, Never>?

        init(id: UUID, endpoint: MediaEndpoint, source: MediaSource, stop: @escaping @Sendable () async -> Void) {
            self.id = id
            self.endpoint = endpoint
            self.source = source
            self.release = stop
            self.expires = DispatchTime.now().uptimeNanoseconds + UInt64(MediaPeer.maxDurationMs) * 1_000_000
        }

        func stop() async {
            // Native teardown must run even when the caller or expiry timer
            // was itself canceled during removal.
            let release = self.release
            await Task { await release() }.value
        }
    }

    private struct Selection {
        let handle: String
        let registration: Registration
        let deadline: UInt64
        var idleDeadline: UInt64

        var expires: UInt64 { min(deadline, idleDeadline) }
    }

    private let lock = NSLock()
    private var registrations: [String: Registration] = [:]
    private var selection: Selection?
    private var idleTask: Task<Void, Never>?
    private var closed = false

    func approve(_ endpoint: MediaEndpoint, stop: @escaping @Sendable () async -> Void) throws -> MediaSource {
        let kinds = Set(endpoint.kinds)
        let formats = Set(endpoint.formats)
        guard (1...128).contains(endpoint.id.utf8.count), (1...128).contains(endpoint.name.utf8.count),
              !kinds.isEmpty, kinds.count == endpoint.kinds.count,
              !formats.isEmpty, formats.count == endpoint.formats.count,
              kinds.contains(.video) == formats.contains(.jpeg),
              (kinds.subtracting([.video]).isEmpty == formats.subtracting([.jpeg]).isEmpty) else {
            throw mediaError("invalid", "invalid media endpoint")
        }
        return try lock.withLock {
            guard !closed else { throw mediaError("canceled", "media service closed") }
            guard registrations[endpoint.id] == nil, registrations.count < 16 else {
                throw mediaError("busy", "media endpoint already active or source limit reached")
            }
            let id = UUID()
            let endpointID = endpoint.id
            let source = MediaSource(formats: endpoint.formats) { [weak self] in
                // Removal is synchronous so close, discovery, or a new approval
                // after native end sees the old registration already withdrawn.
                if let registration = self?.remove(endpoint: endpointID, matching: id) {
                    Task { await registration.stop() }
                }
            }
            let registration = Registration(id: id, endpoint: endpoint, source: source, stop: stop)
            registration.timer = Task { [weak self] in
                do { try await Task.sleep(nanoseconds: UInt64(MediaPeer.maxDurationMs) * 1_000_000) }
                catch { return }
                await self?.remove(endpoint: endpointID, matching: id)?.stop()
            }
            registrations[endpointID] = registration
            return source
        }
    }

    func remove(endpoint: String, matching id: UUID? = nil) -> Registration? {
        lock.withLock { removeLocked(endpoint: endpoint, matching: id) }
    }

    private func removeLocked(endpoint: String, matching id: UUID? = nil) -> Registration? {
        guard let registration = registrations[endpoint], id == nil || registration.id == id else { return nil }
        registrations.removeValue(forKey: endpoint)
        registration.timer?.cancel()
        registration.source.cancel()
        if selection?.registration === registration {
            selection = nil
            idleTask?.cancel()
            idleTask = nil
        }
        return registration
    }

    func close() -> [Registration] {
        lock.withLock {
            closed = true
            return Array(registrations.keys).compactMap { removeLocked(endpoint: $0) }
        }
    }

    func invoke(_ call: Call) async throws -> Data {
        try Task.checkCancellation()
        try call.checkDeadline()
        guard call.payload.count <= 1_024,
              let input = try? JSONSerialization.jsonObject(with: call.payload) as? [String: Any] else {
            throw mediaError("invalid", "invalid media request")
        }
        let result: Data
        let encoder = JSONEncoder()
        switch call.operation {
        case "endpoints":
            guard input.isEmpty else { throw mediaError("invalid", "invalid media request") }
            let endpoints = try lock.withLock {
                guard !closed else { throw mediaError("canceled", "media service closed") }
                return registrations.values.filter { $0.expires > DispatchTime.now().uptimeNanoseconds }
                    .map(\.endpoint).sorted { $0.id < $1.id }
            }
            result = try encoder.encode(Endpoints(endpoints: endpoints))
        case "open":
            guard Set(input.keys) == ["endpoint", "kinds", "durationMs"],
                  let request = try? call.decodePayload(Opening.self) else {
                throw mediaError("invalid", "invalid media request")
            }
            result = try encoder.encode(["session": try open(request)])
        case "read", "stop":
            guard Set(input.keys) == ["session"], let handle = input["session"] as? String else {
                throw mediaError("invalid", "invalid media request")
            }
            if call.operation == "read" {
                result = try encoder.encode(ReadResult(sample: try read(handle)))
            } else {
                let registration = try lock.withLock {
                    let selected = try requireLocked(handle)
                    return removeLocked(endpoint: selected.registration.endpoint.id)
                }
                await registration?.stop()
                result = Data("{}".utf8)
            }
        default:
            throw mediaError("unsupported", "unknown media operation")
        }
        return result
    }

    private func open(_ request: Opening) throws -> String {
        let kinds = Set(request.kinds)
        guard !kinds.isEmpty, kinds.count == request.kinds.count,
              (1...MediaPeer.maxDurationMs).contains(request.durationMs) else {
            throw mediaError("invalid", "invalid media session limits")
        }
        return try lock.withLock {
            let now = DispatchTime.now().uptimeNanoseconds
            guard !closed else { throw mediaError("canceled", "media service closed") }
            guard let registration = registrations[request.endpoint], registration.expires > now,
                  kinds.isSubset(of: Set(registration.endpoint.kinds)) else {
                throw mediaError("denied", "media source or sample kind not approved")
            }
            guard selection == nil else { throw mediaError("busy", "media session already open") }
            guard registration.source.select(kinds, now: now) else { throw mediaError("canceled", "media source ended") }
            let handle = UUID().uuidString.lowercased()
            selection = Selection(handle: handle, registration: registration,
                                  deadline: min(registration.expires, now + UInt64(request.durationMs) * 1_000_000),
                                  idleDeadline: idleDeadline(now))
            idleTask = Task { [weak self] in
                while let remaining = self?.remaining(handle) {
                    if remaining == 0 {
                        await self?.expire(handle)
                        return
                    }
                    do { try await Task.sleep(nanoseconds: remaining) }
                    catch { return }
                }
            }
            return handle
        }
    }

    private func read(_ handle: String) throws -> MediaSample? {
        try lock.withLock {
            let selected = try requireLocked(handle)
            let sample = try selected.registration.source.read()
            selection?.idleDeadline = idleDeadline(DispatchTime.now().uptimeNanoseconds)
            return sample
        }
    }

    private func requireLocked(_ handle: String) throws -> Selection {
        guard let selected = selection, selected.handle == handle,
              selected.expires > DispatchTime.now().uptimeNanoseconds else {
            throw mediaError("canceled", "media session ended")
        }
        return selected
    }

    private func remaining(_ handle: String) -> UInt64? {
        lock.withLock {
            guard let selection, selection.handle == handle else { return nil }
            let now = DispatchTime.now().uptimeNanoseconds
            return selection.expires > now ? selection.expires - now : 0
        }
    }

    private func expire(_ handle: String) async {
        let registration = lock.withLock {
            guard let selection, selection.handle == handle else { return nil as Registration? }
            // A read cannot extend an already expired deadline.
            return removeLocked(endpoint: selection.registration.endpoint.id)
        }
        await registration?.stop()
    }

    private func idleDeadline(_ now: UInt64) -> UInt64 {
        now + UInt64(MediaPeer.idleTimeoutMs) * 1_000_000
    }

    private struct Endpoints: Encodable {
        let endpoints: [MediaEndpoint]
        let maxSampleBytes = MediaPeer.maxSampleBytes
        let maxDurationMs = MediaPeer.maxDurationMs
        let idleTimeoutMs = MediaPeer.idleTimeoutMs
    }

    private struct Opening: Decodable {
        let endpoint: String
        let kinds: [MediaKind]
        let durationMs: Int
    }

    private struct ReadResult: Encodable { let sample: MediaSample? }
}

private func mediaError(_ code: String, _ message: String) -> RemoteError {
    RemoteError(code: code, message: message)
}
