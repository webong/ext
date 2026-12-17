import ExtPluginGuest
import ExtPluginPeer
import Foundation

public enum AudioDirection: String, Codable, Sendable {
    case capture, playback
}

public struct AudioEndpoint: Codable, Sendable {
    public let id: String
    public let name: String
    public let direction: AudioDirection

    public init(id: String, name: String, direction: AudioDirection) {
        self.id = id
        self.name = name
        self.direction = direction
    }
}

public struct AudioGrant: Sendable {
    public let capture: Set<String>
    public let playback: Set<String>

    public init(capture: Set<String> = [], playback: Set<String> = []) {
        self.capture = capture
        self.playback = playback
    }

    fileprivate func permits(_ endpoint: AudioEndpoint) -> Bool {
        (endpoint.direction == .capture ? capture : playback).contains(endpoint.id)
    }
}

public struct AudioSessionLimits: Codable, Sendable {
    public static let packetBytes = 3_840
    public static let durationMilliseconds = 300_000
    public static let idleMilliseconds = 2_000

    public let maxPacketBytes: Int
    public let maxDurationMilliseconds: Int

    enum CodingKeys: String, CodingKey {
        case maxPacketBytes = "max_packet_bytes"
        case maxDurationMilliseconds = "max_duration_ms"
    }

    fileprivate func check() throws {
        guard (4...Self.packetBytes).contains(maxPacketBytes), maxPacketBytes.isMultiple(of: 4),
              (1...Self.durationMilliseconds).contains(maxDurationMilliseconds) else {
            throw RemoteError(code: "invalid", message: "invalid audio session limits")
        }
    }

    fileprivate func checkPacket(_ pcm: Data) throws {
        guard !pcm.isEmpty, pcm.count.isMultiple(of: 4) else {
            throw RemoteError(code: "invalid", message: "PCM must contain whole stereo frames")
        }
        guard pcm.count <= maxPacketBytes else {
            throw RemoteError(code: "too_large", message: "PCM exceeds packet limit")
        }
    }
}

/// A selected native source or sink. Reads and writes must be nonblocking.
/// Call the factory's end callback when the native endpoint ends independently.
public protocol AudioStream: Sendable {
    func read() throws -> Data?
    func write(_ pcm: Data) throws
    func close() async
}

public extension AudioStream {
    func read() throws -> Data? { throw RemoteError(code: "unsupported", message: "stream cannot capture") }
    func write(_ pcm: Data) throws { throw RemoteError(code: "unsupported", message: "stream cannot play") }
}

/// One trust domain. The embedding app authenticates its caller and supplies
/// review before opening a native endpoint. Retain the owner with its service
/// and close it when the owner revokes access or the connection ends.
public final class AudioPeer: Sendable {
    public typealias Open = @Sendable (
        AudioEndpoint, AudioSessionLimits, @escaping @Sendable () -> Void
    ) async throws -> any AudioStream

    public static let contract = ContractRef(name: "ext.system.audio", version: "v1")
    public static let grantContract = ContractRef(name: "ext.system.audio.grant", version: "v1")
    public let service: PeerService
    private let state: AudioSessions

    public static func descriptor(identity: Identity, directions: Set<AudioDirection>) -> Descriptor {
        var operations = [Operation(name: "list", surface: "observation")]
        if directions.contains(.capture) {
            operations += [Operation(name: "open_capture", surface: "action"), Operation(name: "read", surface: "action")]
        }
        if directions.contains(.playback) {
            operations += [Operation(name: "open_playback", surface: "action"), Operation(name: "write", surface: "action")]
        }
        if !directions.isEmpty { operations.append(Operation(name: "stop", surface: "action")) }
        return Descriptor(identity: identity,
                          contracts: [Contract(name: contract.name, version: contract.version, operations: operations)])
    }

    public init(identity: Identity, endpoints: [AudioEndpoint], grant: AudioGrant,
                directions: Set<AudioDirection>? = nil,
                authorize: @escaping @Sendable (Call) async throws -> Void, open: @escaping Open) throws {
        var seen = Set<String>()
        guard endpoints.count <= 64, endpoints.allSatisfy({ endpoint in
            !endpoint.id.isEmpty && endpoint.id.utf8.count <= 256
                && !endpoint.name.isEmpty && endpoint.name.utf8.count <= 256
                && seen.insert(endpoint.id).inserted
        }) else { throw RemoteError(code: "invalid", message: "invalid audio endpoints") }
        let available = Set(endpoints.map(\.direction))
        guard directions?.isSuperset(of: available) ?? true else {
            throw RemoteError(code: "invalid", message: "endpoints require an advertised direction")
        }
        let state = AudioSessions(endpoints: endpoints, grant: grant, open: open)
        self.state = state
        service = try PeerService(descriptor: Self.descriptor(identity: identity, directions: directions ?? available),
                                  authorize: authorize) { call in try await state.invoke(call) }
    }

    /// Serves one installed Ext resource guest. The normal Ext JSON-line
    /// channel must supply the declared reverse grant for every transfer.
    #if os(macOS)
    public func servingGuest() throws -> Guest {
        var descriptor = service.descriptor
        descriptor.reverse = [Contract(name: Self.grantContract.name, version: Self.grantContract.version,
                                       operations: [Operation(name: "authorize", surface: "action")])]
        return try Guest(descriptor: descriptor, maxCallMilliseconds: 5_000) { [state] call in
            let result = AudioGuestResult()
            let finished = DispatchSemaphore(value: 0)
            Task.detached {
                defer { finished.signal() }
                do {
                    let payload = try await state.invoke(call) { call, endpoint in
                        await Self.reverseGrant(call, endpoint)
                    }
                    result.set(.success(payload))
                } catch {
                    result.set(.failure(error))
                }
            }
            finished.wait()
            return try result.get()
        }
    }

    private static func reverseGrant(_ call: Call, _ endpoint: AudioEndpoint) async -> Bool {
        guard let reverse = call.reverse else { return false }
        return await withCheckedContinuation { continuation in
            DispatchQueue.global().async {
                struct GrantReply: Decodable { let allowed: Bool }
                let payload = try? JSONEncoder().encode(["endpoint_id": endpoint.id, "direction": endpoint.direction.rawValue])
                let response = try? reverse.call(grantContract, "authorize", payload: payload, timeout: 0.5)
                let grant = response.flatMap { try? JSONDecoder().decode(GrantReply.self, from: $0) }
                continuation.resume(returning: grant?.allowed == true)
            }
        }
    }
    #endif

    public func close() async {
        service.close()
        await state.close()
    }

    deinit {
        service.close()
        let state = self.state
        Task { await state.close() }
    }
}

private struct Opening: Decodable {
    let endpoint_id: String
    let limits: AudioSessionLimits

    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        endpoint_id = try values.decode(String.self, forKey: .endpointID)
        limits = try AudioSessionLimits(from: decoder)
    }

    private enum CodingKeys: String, CodingKey { case endpointID = "endpoint_id" }
}

private struct Opened: Encodable {
    struct Format: Encodable {
        let encoding = "pcm_s16le"
        let sample_rate = 48_000
        let channels = 2
    }
    let session_id: String
    let format = Format()
    let max_packet_bytes: Int
    let max_duration_ms: Int
    let idle_timeout_ms = AudioSessionLimits.idleMilliseconds
}

private struct SessionRequest: Decodable { let session_id: String }
private struct WriteRequest: Decodable {
    let session_id: String
    let pcm_base64: String
}
private struct ReadResult: Encodable {
    let data: Data?
    func encode(to encoder: Encoder) throws {
        var values = encoder.container(keyedBy: CodingKeys.self)
        try values.encode(data, forKey: .pcm)
    }
    private enum CodingKeys: String, CodingKey { case pcm = "pcm_base64" }
}
private struct Empty: Codable {}

private actor AudioSessions {
    private struct Active {
        let stream: any AudioStream
        let endpoint: AudioEndpoint
        let limits: AudioSessionLimits
        let hardDeadline: UInt64
        var idleDeadline: UInt64
    }

    private let endpoints: [AudioEndpoint]
    private let grant: AudioGrant
    private let open: AudioPeer.Open
    private var sessions: [String: Active] = [:]
    private var timers: [String: Task<Void, Never>] = [:]
    private var reserved = Set<AudioDirection>()
    private var opening: [String: Task<any AudioStream, Error>] = [:]
    private var closing: [String: (direction: AudioDirection, release: Task<Void, Never>)] = [:]
    private var closeWaiters: [CheckedContinuation<Void, Never>] = []
    private var closed = false

    init(endpoints: [AudioEndpoint], grant: AudioGrant, open: @escaping AudioPeer.Open) {
        self.endpoints = endpoints
        self.grant = grant
        self.open = open
    }

    typealias AuthorizeEndpoint = @Sendable (Call, AudioEndpoint) async -> Bool

    func invoke(_ call: Call, authorizeEndpoint: AuthorizeEndpoint? = nil) async throws -> Data {
        try Task.checkCancellation()
        try call.checkDeadline()
        guard !closed else { throw failure("canceled", "audio service closed") }
        let encoder = JSONEncoder()
        guard call.payload.count <= AudioSessionLimits.packetBytes / 3 * 4 + 1_024 else {
            throw failure("too_large", "audio request exceeds bounds")
        }
        do {
            switch call.operation {
            case "list":
                return try encoder.encode(["endpoints": endpoints])
            case "open_capture", "open_playback":
                let direction: AudioDirection = call.operation == "open_capture" ? .capture : .playback
                let opened = try await start(call.decodePayload(Opening.self), direction: direction, call: call,
                                             authorizeEndpoint: authorizeEndpoint)
                return try encoder.encode(opened)
            case "read":
                let id = try call.decodePayload(SessionRequest.self).session_id
                let active = try await transfer(id, direction: .capture, call: call, authorizeEndpoint: authorizeEndpoint)
                let pcm = try active.stream.read()
                if let pcm { try active.limits.checkPacket(pcm) }
                touch(id)
                return try encoder.encode(ReadResult(data: pcm))
            case "write":
                let request = try call.decodePayload(WriteRequest.self)
                let active = try await transfer(request.session_id, direction: .playback, call: call,
                                                authorizeEndpoint: authorizeEndpoint)
                let ceiling = (active.limits.maxPacketBytes + 2) / 3 * 4
                guard request.pcm_base64.utf8.count <= ceiling else {
                    throw failure("too_large", "PCM exceeds packet limit")
                }
                guard let pcm = Data(base64Encoded: request.pcm_base64),
                      pcm.base64EncodedString() == request.pcm_base64 else {
                    throw failure("invalid", "invalid PCM base64")
                }
                try active.limits.checkPacket(pcm)
                try active.stream.write(pcm)
                touch(request.session_id)
                return try encoder.encode(Empty())
            case "stop":
                let id = try call.decodePayload(SessionRequest.self).session_id
                _ = try await require(id)
                await stop(id)
                return try encoder.encode(Empty())
            default:
                throw failure("unsupported", "unknown audio operation")
            }
        } catch is DecodingError {
            throw failure("invalid", "invalid audio request")
        } catch is CancellationError {
            throw failure("canceled", "audio call canceled")
        }
    }

    func close() async {
        closed = true
        for task in opening.values { task.cancel() }
        for id in Array(sessions.keys) { await stop(id) }
        for pending in Array(closing.values) { await pending.release.value }
        if !opening.isEmpty {
            await withCheckedContinuation { closeWaiters.append($0) }
        }
    }

    private func start(_ request: Opening, direction: AudioDirection, call: Call,
                       authorizeEndpoint: AuthorizeEndpoint?) async throws -> Opened {
        try request.limits.check()
        guard !request.endpoint_id.isEmpty, request.endpoint_id.utf8.count <= 256 else {
            throw failure("invalid", "invalid audio endpoint ID")
        }
        guard let endpoint = endpoints.first(where: { $0.id == request.endpoint_id && $0.direction == direction }),
              grant.permits(endpoint) else { throw failure("denied", "audio endpoint not approved") }
        if let authorizeEndpoint, !(await authorizeEndpoint(call, endpoint)) {
            throw failure("denied", "host declined audio endpoint")
        }
        // A session that expired or was stopped is gone from `sessions` before its stream has closed;
        // its direction stays reserved until then, so an open right after it waits for that close.
        while let pending = closing.values.first(where: { $0.direction == direction }) {
            await pending.release.value
        }
        guard !closed else { throw failure("canceled", "audio service closed") }
        try Task.checkCancellation()
        try call.checkDeadline()
        guard reserved.insert(direction).inserted else { throw failure("busy", "audio direction is already open") }
        let id = UUID().uuidString.lowercased()
        let attempt = Task { [open, weak self] in
            try await open(endpoint, request.limits) { [weak self] in
                Task { await self?.stop(id) }
            }
        }
        opening[id] = attempt
        defer { finishOpening(id) }
        let stream: any AudioStream
        do {
            stream = try await withTaskCancellationHandler(operation: { try await attempt.value },
                                                           onCancel: { attempt.cancel() })
        } catch {
            reserved.remove(direction)
            throw error
        }
        do {
            guard !attempt.isCancelled, !closed else { throw failure("canceled", "audio endpoint ended") }
            try Task.checkCancellation()
            try call.checkDeadline()
        } catch {
            await Task.detached { await stream.close() }.value
            reserved.remove(direction)
            throw error
        }
        let now = DispatchTime.now().uptimeNanoseconds
        sessions[id] = Active(stream: stream, endpoint: endpoint, limits: request.limits,
                              hardDeadline: now + milliseconds(request.limits.maxDurationMilliseconds),
                              idleDeadline: now + milliseconds(AudioSessionLimits.idleMilliseconds))
        timers[id] = Task { [weak self] in
            while let delay = await self?.timeUntilExpiry(id) {
                if delay == 0 {
                    await self?.expire(id)
                    return
                }
                do { try await Task.sleep(nanoseconds: delay) }
                catch { return }
            }
        }
        return Opened(session_id: id, max_packet_bytes: request.limits.maxPacketBytes,
                      max_duration_ms: request.limits.maxDurationMilliseconds)
    }

    private func finishOpening(_ id: String) {
        opening.removeValue(forKey: id)
        guard opening.isEmpty else { return }
        let waiters = closeWaiters
        closeWaiters.removeAll()
        for waiter in waiters { waiter.resume() }
    }

    private func require(_ id: String, direction: AudioDirection? = nil) async throws -> Active {
        guard let active = sessions[id], let remaining = timeUntilExpiry(id) else {
            throw failure("not_found", "audio session is unavailable")
        }
        guard remaining > 0 else {
            await stop(id)
            throw failure("not_found", "audio session expired")
        }
        guard direction == nil || active.endpoint.direction == direction else {
            throw failure("denied", "audio direction not approved")
        }
        return active
    }

    private func transfer(_ id: String, direction: AudioDirection, call: Call,
                          authorizeEndpoint: AuthorizeEndpoint?) async throws -> Active {
        let active = try await require(id, direction: direction)
        try Task.checkCancellation()
        try call.checkDeadline()
        guard let authorizeEndpoint else { return active }
        guard await authorizeEndpoint(call, active.endpoint) else {
            await stop(id)
            throw failure("denied", "host revoked audio endpoint")
        }
        try Task.checkCancellation()
        try call.checkDeadline()
        return try await require(id, direction: direction)
    }

    private func expire(_ id: String) async {
        guard timeUntilExpiry(id) == 0 else { return }
        timers.removeValue(forKey: id)
        await stop(id)
    }

    private func touch(_ id: String) {
        sessions[id]?.idleDeadline = DispatchTime.now().uptimeNanoseconds
            + milliseconds(AudioSessionLimits.idleMilliseconds)
    }

    private func timeUntilExpiry(_ id: String) -> UInt64? {
        guard let active = sessions[id] else { return nil }
        let expiry = min(active.hardDeadline, active.idleDeadline)
        let now = DispatchTime.now().uptimeNanoseconds
        return expiry > now ? expiry - now : 0
    }

    private func stop(_ id: String) async {
        opening[id]?.cancel()
        guard let active = sessions.removeValue(forKey: id) else { return }
        timers.removeValue(forKey: id)?.cancel()
        let direction = active.endpoint.direction
        // The release frees the direction itself, so whoever awaits it finds the direction free.
        let release = Task { [weak self] in
            await Task.detached { await active.stream.close() }.value
            await self?.finishClosing(id, direction: direction)
        }
        closing[id] = (direction, release)
        await release.value
    }

    private func finishClosing(_ id: String, direction: AudioDirection) {
        closing.removeValue(forKey: id)
        reserved.remove(direction)
    }

    private func milliseconds(_ value: Int) -> UInt64 { UInt64(value) * 1_000_000 }
    private func failure(_ code: String, _ message: String) -> RemoteError { RemoteError(code: code, message: message) }
}

#if os(macOS)
private final class AudioGuestResult: @unchecked Sendable {
    private let lock = NSLock()
    private var result: Result<Data, Error> = .failure(PeerError.unavailable)

    func set(_ value: Result<Data, Error>) {
        lock.lock()
        result = value
        lock.unlock()
    }

    func get() throws -> Data {
        lock.lock()
        defer { lock.unlock() }
        return try result.get()
    }
}
#endif
