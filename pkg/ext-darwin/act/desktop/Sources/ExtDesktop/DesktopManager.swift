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

/// One live (or ended) virtual machine backing an `ext.system.desktop/v1` handle.
public protocol DesktopVMInstance: AnyObject {
    var guestOS: DesktopGuestOS { get }
    var boundary: String { get }
    var state: DesktopState { get }
    var displays: [DesktopDisplayInfo] { get }
    var features: DesktopFeatures { get }

    func launch(argv: [String], environment: [String: String], timeoutMS: Int64) throws -> DesktopLaunchResponse
    func windows(limit: Int) throws -> [DesktopWindow]
    func wait(after: String, events: [String], limit: Int, timeoutMS: Int64) throws -> DesktopWaitResponse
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

/// Manages `ext.system.desktop/v1` handles, concurrency limits, environment forwarding, and
/// contract validation over a `DesktopVMBackend`.
public final class DesktopManager {
    /// Apple's macOS licence allows at most two concurrent macOS VMs on one host.
    public static let macOSLicenseLimit = 2

    private let lock = NSLock()
    private let backend: DesktopVMBackend
    private let maxLinuxDesktops: Int
    private let hostEnvironment: () -> [String: String]
    private var desktops: [String: DesktopVMInstance] = [:]

    public init(
        backend: DesktopVMBackend,
        maxLinuxDesktops: Int = 16,
        hostEnvironment: @escaping () -> [String: String] = { ProcessInfo.processInfo.environment }
    ) {
        self.backend = backend
        self.maxLinuxDesktops = max(1, maxLinuxDesktops)
        self.hostEnvironment = hostEnvironment
    }

    public func create(_ request: DesktopCreateRequest) throws -> DesktopCreateResponse {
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
            timeoutMS: request.timeoutMS,
            guestOS: guestOS
        )
        let instance = try backend.createVM(spec: spec)
        let response = DesktopCreateResponse(
            desktop: handle,
            displays: instance.displays,
            boundary: instance.boundary,
            features: instance.features
        )
        try request.validateResponse(response)

        lock.lock()
        // Re-check quota under lock in case concurrent create calls raced.
        let countAfter = desktops.values.filter { $0.guestOS == guestOS }.count
        if countAfter >= quota {
            lock.unlock()
            try? instance.stop()
            throw DesktopError.limit("desktop limit reached for \(guestOS.rawValue) guests")
        }
        desktops[handle] = instance
        lock.unlock()
        return response
    }

    public func describe(_ request: DesktopHandleRequest) throws -> DesktopDescribeResponse {
        try request.validate()
        let instance = try lookup(request.desktop)
        let response = DesktopDescribeResponse(
            displays: instance.displays,
            features: instance.features,
            state: instance.state
        )
        try response.validate()
        return response
    }

    public func launch(_ request: DesktopLaunchRequest) throws -> DesktopLaunchResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let hostEnv = hostEnvironment()
        var forwarded: [String: String] = [:]
        for name in request.environment {
            if let value = hostEnv[name] {
                forwarded[name] = value
            }
        }
        let response = try instance.launch(argv: request.argv, environment: forwarded, timeoutMS: request.timeoutMS)
        try response.validate()
        return response
    }

    public func windows(_ request: DesktopWindowsRequest) throws -> DesktopWindowsResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let response = DesktopWindowsResponse(windows: try instance.windows(limit: request.limit))
        try request.validateResponse(response)
        return response
    }

    public func wait(_ request: DesktopWaitRequest) throws -> DesktopWaitResponse {
        try request.validate()
        let instance = try requireRunning(request.desktop)
        let response = try instance.wait(
            after: request.after,
            events: request.events,
            limit: request.limit,
            timeoutMS: request.timeoutMS
        )
        try request.validateResponse(response)
        return response
    }

    public func destroy(_ request: DesktopHandleRequest) throws -> DesktopDestroyResponse {
        try request.validate()
        lock.lock()
        guard let instance = desktops.removeValue(forKey: request.desktop) else {
            lock.unlock()
            throw DesktopError.stale("unknown or destroyed desktop handle")
        }
        lock.unlock()
        try instance.stop()
        return DesktopDestroyResponse()
    }

    /// Stops every live desktop managed by this provider (used on guest shutdown).
    public func destroyAll() {
        lock.lock()
        let active = Array(desktops.values)
        desktops.removeAll()
        lock.unlock()
        for instance in active {
            try? instance.stop()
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
