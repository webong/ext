import Foundation

/// Identifies the guest OS running inside a Virtualization.framework VM.
/// Apple's macOS licence caps concurrent macOS VMs on one host at two; Linux VMs do not count
/// toward that limit (`docs/adr-agent-desktop.md`, decision 10).
public enum DesktopGuestOS: String, Codable, Equatable, Sendable {
    case macOS = "macos"
    case linux = "linux"
}

/// Configuration for one VM desktop instance created by a backend.
public struct DesktopVMSpec: Equatable, Sendable {
    public let handle: String
    public let width: Int
    public let height: Int
    public let scale: Double
    public let timeoutMS: Int64
    public let guestOS: DesktopGuestOS

    public init(handle: String, width: Int, height: Int, scale: Double, timeoutMS: Int64, guestOS: DesktopGuestOS) {
        self.handle = handle
        self.width = width
        self.height = height
        self.scale = scale
        self.timeoutMS = timeoutMS
        self.guestOS = guestOS
    }
}

/// One live (or ended) virtual machine backing an `ext.system.surface.desktop/v1` handle.
public protocol DesktopVMInstance: AnyObject {
    /// The desktop's handle, which the guest inside the VM issued. Everything it hands out later names
    /// the same desktop, so the provider passes handles on as they are.
    var desktop: String { get }
    var guestOS: DesktopGuestOS { get }
    var boundary: String { get }
    var state: DesktopState { get }
    var displays: [DesktopDisplayInfo] { get }
    var features: DesktopFeatures { get }

    /// Asks the VM for the desktop's state, which is `ended` too when the VM runs on without it.
    func currentState(withinMS: Int64) -> DesktopState
    // `timeoutMS` is the request's own; the caller gives up after `withinMS`.
    func launch(argv: [String], environment: [String: String], timeoutMS: Int64, withinMS: Int64) throws -> DesktopLaunchResponse
    func windows(limit: Int, withinMS: Int64) throws -> [DesktopWindow]
    func wait(after: String, events: [String], limit: Int, timeoutMS: Int64, withinMS: Int64) throws -> DesktopWaitResponse
    /// Passes a call of the session or media contract to the guest in the VM. `payload` and the result
    /// are JSON objects.
    func forward(contract: String, operation: String, payload: Data, withinMS: Int64) throws -> Data
    /// Stops the VM and returns once it has stopped.
    func stop() throws
}

/// Seam between `DesktopManager` (protocol/lifecycle rules) and the native hypervisor.
public protocol DesktopVMBackend {
    var guestOS: DesktopGuestOS { get }
    func createVM(spec: DesktopVMSpec) throws -> DesktopVMInstance
}

/// Bounded in-memory event ring for a desktop instance, producing opaque cursors (`c:<seq>`)
/// and setting `dropped: true` when a caller's cursor has fallen behind the retained window.
public final class DesktopEventLog {
    private struct Entry {
        let sequence: UInt64
        let event: DesktopEvent
    }

    private let lock = NSLock()
    private let capacity: Int
    private var entries: [Entry] = []
    private var nextSequence: UInt64 = 1
    private var droppedBefore: UInt64 = 0

    public init(capacity: Int = 1024) {
        self.capacity = max(1, capacity)
    }

    public func append(_ event: DesktopEvent) {
        lock.lock()
        defer { lock.unlock() }
        let seq = nextSequence
        nextSequence += 1
        entries.append(Entry(sequence: seq, event: event))
        if entries.count > capacity {
            let evicted = entries.removeFirst()
            droppedBefore = evicted.sequence
        }
    }

    public func read(after cursor: String, kinds: Set<String>, limit: Int) throws -> DesktopWaitResponse {
        lock.lock()
        defer { lock.unlock() }
        let afterSeq: UInt64
        if cursor.isEmpty {
            afterSeq = 0
        } else {
            guard cursor.hasPrefix("c:"), let parsed = UInt64(cursor.dropFirst(2)) else {
                throw DesktopError.invalid("invalid event cursor")
            }
            afterSeq = parsed
        }
        let dropped = !cursor.isEmpty && afterSeq < droppedBefore
        var matched: [DesktopEvent] = []
        var lastSeq = max(afterSeq, nextSequence - 1)
        if !entries.isEmpty {
            lastSeq = afterSeq
            for entry in entries where entry.sequence > afterSeq {
                lastSeq = entry.sequence
                if kinds.contains(entry.event.kind) {
                    matched.append(entry.event)
                    if matched.count == limit {
                        break
                    }
                }
            }
        }
        let nextCursor = "c:\(lastSeq)"
        return DesktopWaitResponse(events: matched, cursor: nextCursor, dropped: dropped ? true : nil)
    }
}

/// Manages `ext.system.surface.desktop/v1` handles, concurrency limits, environment forwarding, and
/// contract validation over a `DesktopVMBackend`.
public final class DesktopManager {
    /// Apple's macOS licence allows at most two concurrent macOS VMs on one host.
    public static let macOSLicenseLimit = 2

    private let lock = NSLock()
    private let backend: DesktopVMBackend
    private let maxLinuxDesktops: Int
    private let hostEnvironment: () -> [String: String]
    private var desktops: [String: DesktopVMInstance] = [:]
    /// The desktop of each window and media session a VM has named.
    private var owners: [String: String] = [:]

    public init(
        backend: DesktopVMBackend,
        maxLinuxDesktops: Int = 16,
        hostEnvironment: @escaping () -> [String: String] = { ProcessInfo.processInfo.environment }
    ) {
        self.backend = backend
        self.maxLinuxDesktops = max(1, maxLinuxDesktops)
        self.hostEnvironment = hostEnvironment
    }

    public func create(_ request: DesktopCreateRequest, withinMS: Int64 = DesktopWire.maxCreateTimeoutMS) throws -> DesktopCreateResponse {
        try request.validate()
        let guestOS = backend.guestOS

        lock.lock()
        let activeForOS = desktops.values.filter { $0.guestOS == guestOS }.count
        let quota = guestOS == .macOS ? Self.macOSLicenseLimit : maxLinuxDesktops
        guard activeForOS < quota else {
            lock.unlock()
            throw DesktopError.limit("desktop limit reached for \(guestOS.rawValue) guests")
        }
        lock.unlock()

        let handle = UUID().uuidString.lowercased()
        let spec = DesktopVMSpec(
            handle: handle,
            width: request.width,
            height: request.height,
            scale: request.scale,
            timeoutMS: min(request.timeoutMS, withinMS),
            guestOS: guestOS
        )
        let instance = try backend.createVM(spec: spec)
        let response = DesktopCreateResponse(
            desktop: instance.desktop,
            displays: instance.displays,
            boundary: instance.boundary,
            features: instance.features
        )
        do {
            try request.validateResponse(response)
        } catch {
            try? instance.stop()
            throw error
        }

        lock.lock()
        // Re-check quota under lock in case concurrent create calls raced.
        let countAfter = desktops.values.filter { $0.guestOS == guestOS }.count
        if countAfter >= quota || desktops[instance.desktop] != nil {
            lock.unlock()
            try? instance.stop()
            throw DesktopError.limit("desktop limit reached for \(guestOS.rawValue) guests")
        }
        desktops[instance.desktop] = instance
        lock.unlock()
        return response
    }

    public func describe(_ request: DesktopHandleRequest, withinMS: Int64 = DesktopWire.maxTimeoutMS) throws -> DesktopDescribeResponse {
        try request.validate()
        let instance = try lookup(request.desktop)
        let response = DesktopDescribeResponse(
            displays: instance.displays,
            features: instance.features,
            state: instance.currentState(withinMS: withinMS)
        )
        try response.validate()
        return response
    }

    public func launch(_ request: DesktopLaunchRequest, withinMS: Int64 = DesktopWire.maxTimeoutMS) throws -> DesktopLaunchResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let hostEnv = hostEnvironment()
        var forwarded: [String: String] = [:]
        for name in request.environment {
            if let value = hostEnv[name] {
                forwarded[name] = value
            }
        }
        let response = try instance.launch(argv: request.argv, environment: forwarded, timeoutMS: request.timeoutMS, withinMS: withinMS)
        try response.validate()
        return response
    }

    public func windows(_ request: DesktopWindowsRequest, withinMS: Int64 = DesktopWire.maxTimeoutMS) throws -> DesktopWindowsResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let response = DesktopWindowsResponse(windows: try instance.windows(limit: request.limit, withinMS: withinMS))
        try request.validateResponse(response)
        own(response.windows.map { $0.window }, by: request.desktop)
        return response
    }

    public func wait(_ request: DesktopWaitRequest, withinMS: Int64 = DesktopWire.maxTimeoutMS) throws -> DesktopWaitResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let response = try instance.wait(
            after: request.after,
            events: request.events,
            limit: request.limit,
            timeoutMS: request.timeoutMS,
            withinMS: withinMS
        )
        try request.validateResponse(response)
        own(response.events.compactMap { $0.window }, by: request.desktop)
        return response
    }

    public func destroy(_ request: DesktopHandleRequest) throws -> DesktopDestroyResponse {
        try request.validate()
        // A VM that did not stop keeps its handle and its slot, so destroy can be tried again.
        try lookup(request.desktop).stop()
        lock.withLock {
            desktops[request.desktop] = nil
            owners = owners.filter { $0.value != request.desktop }
        }
        return DesktopDestroyResponse()
    }

    /// Stops every live desktop managed by this provider (used on guest shutdown).
    public func destroyAll() {
        lock.lock()
        let active = Array(desktops.values)
        desktops.removeAll()
        owners.removeAll()
        lock.unlock()
        for instance in active {
            try? instance.stop()
        }
    }

    // MARK: - The session and media contracts

    /// Serves a call of `ext.system.surface.session/v1` or `ext.system.media/v1` with the VM that the
    /// handle in it belongs to. The guest there checks the request.
    public func forward(contract: String, operation: String, payload: Data, withinMS: Int64) throws -> Data {
        guard let fields = try? JSONSerialization.jsonObject(with: payload.isEmpty ? Data("{}".utf8) : payload) as? [String: Any] else {
            throw DesktopError.invalid("the request must be an object")
        }
        switch (contract, operation) {
        case (DesktopWire.mediaContract, "endpoints"):
            return try gather(contract, operation, payload, "endpoints", limit: .max, withinMS: withinMS)
        case (DesktopWire.sessionContract, "discover"):
            // Every VM numbers its processes itself, so more than one may have the PID.
            return try gather(contract, operation, payload, "windows", limit: fields["limit"] as? Int ?? 0, withinMS: withinMS)
        default:
            let named = fields[operation == "open" ? "endpoint" : contract == DesktopWire.mediaContract ? "session" : "window"]
            guard let handle = named as? String, (try? DesktopWire.validateHandle(handle)) != nil else {
                throw DesktopError.invalid("a handle must be a lowercase UUID")
            }
            let owner: String? = operation == "open" ? handle : lock.withLock { owners[handle] }
            guard let desktop = owner else { throw DesktopError.stale("the handle names nothing that is open") }
            let answer = try requireRunning(desktop).forward(contract: contract, operation: operation, payload: payload, withinMS: withinMS)
            if operation == "open", let opened = (try JSONSerialization.jsonObject(with: answer) as? [String: Any])?["session"] as? String {
                own([opened], by: desktop)
            }
            return answer
        }
    }

    /// Asks every running desktop and joins their lists.
    private func gather(_ contract: String, _ operation: String, _ payload: Data, _ list: String, limit: Int, withinMS: Int64) throws -> Data {
        let running = lock.withLock { desktops.filter { $0.value.state == .running } }.sorted { $0.key < $1.key }
        guard !running.isEmpty else {
            guard list == "windows" else { throw DesktopError.unavailable("there is no desktop") }
            return Data(#"{"windows":[]}"#.utf8)
        }
        let deadline = DispatchTime.now().uptimeNanoseconds + UInt64(max(1, withinMS)) * 1_000_000
        var joined: [String: Any] = [:]
        var items: [Any] = []
        for (desktop, instance) in running {
            let answer: Data
            let now = DispatchTime.now().uptimeNanoseconds
            guard now < deadline else { throw DesktopError.timeout("the desktops did not all answer in time") }
            do {
                answer = try instance.forward(contract: contract, operation: operation, payload: payload, withinMS: Int64((deadline - now) / 1_000_000))
            } catch where instance.state != .running {
                continue
            }
            guard let fields = try JSONSerialization.jsonObject(with: answer) as? [String: Any], let some = fields[list] as? [[String: Any]] else {
                throw DesktopError.unavailable("the desktop's VM broke the protocol")
            }
            own(some.compactMap { $0["window"] as? String }, by: desktop)
            joined = fields
            items += some as [Any]
        }
        joined[list] = Array(items.prefix(limit))
        return try JSONSerialization.data(withJSONObject: joined)
    }

    /// A VM can't take over a handle that another one issued.
    private func own(_ handles: [String], by desktop: String) {
        lock.withLock {
            guard desktops[desktop] != nil else { return }
            for handle in handles where owners[handle] == nil { owners[handle] = desktop }
        }
    }

    private func lookup(_ handle: String) throws -> DesktopVMInstance {
        lock.lock()
        defer { lock.unlock() }
        guard let instance = desktops[handle] else {
            throw DesktopError.stale("unknown or destroyed desktop handle")
        }
        return instance
    }

    private func requireRunning(_ handle: String) throws -> DesktopVMInstance {
        let instance = try lookup(handle)
        guard instance.state == .running else {
            throw DesktopError.unavailable("desktop has ended; call destroy to release it")
        }
        return instance
    }
}
