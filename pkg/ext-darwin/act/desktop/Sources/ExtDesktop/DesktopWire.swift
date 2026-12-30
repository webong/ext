import Foundation

/// Wire constants and limits of `ext.system.surface.desktop/v1` (`tests/fixtures/system/surface/v1/desktop.json`).
public enum DesktopWire {
    public static let contractName = "ext.system.surface.desktop"
    public static let contractVersion = "v1"
    public static let protocolName = "\(contractName)/\(contractVersion)"

    /// The contracts that the guest inside a desktop's VM serves beside this one.
    public static let sessionContract = "ext.system.surface.session"
    public static let mediaContract = "ext.system.media"

    public static let maxPoints = 8192
    public static let maxScale: Double = 4
    public static let maxDisplays = 16
    public static let maxCreateTimeoutMS: Int64 = 600_000
    public static let maxTimeoutMS: Int64 = 30_000
    public static let maxArgs = 256
    public static let maxArgBytes = 32_768
    public static let maxEnvNames = 256
    public static let maxEnvNameBytes = 256
    public static let maxWindows = 256
    public static let maxEvents = 256
    public static let maxRegions = 64
    public static let maxCursorBytes = 256
    public static let maxProcessStartIDBytes = 256

    public static let boundaries: [String] = [
        "in-process", "process", "confined", "runtime", "container", "kernel",
    ]
    public static let operations: [String] = [
        "create", "describe", "launch", "windows", "wait", "destroy",
    ]
    public static let eventKinds: [String] = [
        "window-opened", "window-closed", "window-moved", "window-focused", "damage",
    ]
    public static let states: [String] = ["running", "ended"]
    public static let validErrorCodes: Set<String> = [
        "invalid", "stale", "limit", "denied", "unsupported", "timeout", "unavailable", "canceled",
    ]

    public static func validateHandle(_ handle: String) throws {
        let bytes = Array(handle.utf8)
        guard bytes.count == 36 else {
            throw DesktopError.invalid("desktop handle must be a lowercase UUID")
        }
        for i in 0..<36 {
            let b = bytes[i]
            if i == 8 || i == 13 || i == 18 || i == 23 {
                guard b == 45 else { throw DesktopError.invalid("desktop handle must be a lowercase UUID") }
            } else {
                let digit = b >= 48 && b <= 57
                let lowerHex = b >= 97 && b <= 102
                guard digit || lowerHex else {
                    throw DesktopError.invalid("desktop handle must be a lowercase UUID")
                }
            }
        }
    }

    public static func validateEnvName(_ name: String) throws {
        let bytes = Array(name.utf8)
        guard !bytes.isEmpty, bytes.count <= maxEnvNameBytes else {
            throw DesktopError.invalid("invalid environment variable name")
        }
        for (index, b) in bytes.enumerated() {
            let alpha = (b >= 65 && b <= 90) || (b >= 97 && b <= 122) || b == 95
            let digit = b >= 48 && b <= 57
            if index == 0 {
                guard alpha else { throw DesktopError.invalid("invalid environment variable name") }
            } else {
                guard alpha || digit else { throw DesktopError.invalid("invalid environment variable name") }
            }
        }
    }

    public static func validateTimeout(_ ms: Int64, max: Int64) throws {
        guard ms >= 1, ms <= max else {
            throw DesktopError.invalid("timeout is outside the supported range")
        }
    }
}

/// Stable error codes of `ext.system.surface.desktop/v1` (`tests/fixtures/system/codes.json`).
public enum DesktopError: Error, Equatable, Sendable {
    case invalid(String)
    case stale(String)
    case limit(String)
    case denied(String)
    case unsupported(String)
    case timeout(String)
    case unavailable(String)
    case canceled(String)

    public var code: String {
        switch self {
        case .invalid: return "invalid"
        case .stale: return "stale"
        case .limit: return "limit"
        case .denied: return "denied"
        case .unsupported: return "unsupported"
        case .timeout: return "timeout"
        case .unavailable: return "unavailable"
        case .canceled: return "canceled"
        }
    }

    public var message: String {
        switch self {
        case .invalid(let m), .stale(let m), .limit(let m), .denied(let m),
             .unsupported(let m), .timeout(let m), .unavailable(let m), .canceled(let m):
            return m
        }
    }
}

public struct DesktopBounds: Codable, Equatable, Sendable {
    public let x: Int
    public let y: Int
    public let width: Int
    public let height: Int

    public init(x: Int, y: Int, width: Int, height: Int) {
        self.x = x
        self.y = y
        self.width = width
        self.height = height
    }

    public func validate() throws {
        guard width > 0, height > 0 else {
            throw DesktopError.invalid("bounds must have positive width and height")
        }
    }
}

public struct DesktopDisplayInfo: Codable, Equatable, Sendable {
    public let id: String
    public let bounds: DesktopBounds
    public let scale: Double
    public let primary: Bool

    public init(id: String, bounds: DesktopBounds, scale: Double = 0, primary: Bool = false) {
        self.id = id
        self.bounds = bounds
        self.scale = scale
        self.primary = primary
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(String.self, forKey: .id)
        bounds = try c.decode(DesktopBounds.self, forKey: .bounds)
        scale = try c.decodeIfPresent(Double.self, forKey: .scale) ?? 0
        primary = try c.decodeIfPresent(Bool.self, forKey: .primary) ?? false
    }

    public func validate() throws {
        guard !id.isEmpty, scale.isFinite, scale >= 0 else {
            throw DesktopError.invalid("display requires a non-empty id and non-negative scale")
        }
        try bounds.validate()
    }
}

public func validateDesktopDisplays(_ displays: [DesktopDisplayInfo]) throws {
    guard !displays.isEmpty, displays.count <= DesktopWire.maxDisplays else {
        throw DesktopError.invalid("a desktop needs between 1 and \(DesktopWire.maxDisplays) displays")
    }
    var seen = Set<String>()
    var primaries = 0
    for display in displays {
        try display.validate()
        guard seen.insert(display.id).inserted else {
            throw DesktopError.invalid("display ids must be unique")
        }
        if display.primary { primaries += 1 }
    }
    guard primaries == 1 else {
        throw DesktopError.invalid("a desktop must have exactly one primary display")
    }
}

public struct DesktopFeatures: Codable, Equatable, Sendable {
    public let capture: String
    public let pointer: String
    public let keyboard: String
    public let accessibility: String
    public let inputKinds: [String]?

    public init(
        capture: String,
        pointer: String,
        keyboard: String,
        accessibility: String,
        inputKinds: [String]? = nil
    ) {
        self.capture = capture
        self.pointer = pointer
        self.keyboard = keyboard
        self.accessibility = accessibility
        self.inputKinds = inputKinds
    }

    enum CodingKeys: String, CodingKey {
        case capture, pointer, keyboard, accessibility
        case inputKinds = "input_kinds"
    }

    public func validate() throws {
        let validStatuses: Set<String> = ["available", "denied", "unsupported"]
        for status in [capture, pointer, keyboard, accessibility] {
            guard validStatuses.contains(status) else {
                throw DesktopError.invalid("feature status is unknown")
            }
        }
        if let inputKinds {
            var seen = Set<String>()
            for kind in inputKinds {
                guard seen.insert(kind).inserted else {
                    throw DesktopError.invalid("duplicate input kind")
                }
                switch kind {
                case "pointer-move", "pointer-click", "pointer-drag", "pointer-scroll":
                    if pointer == "unsupported" {
                        throw DesktopError.invalid("pointer input kinds require a pointer mechanism")
                    }
                case "keyboard-text", "keyboard-key":
                    if keyboard == "unsupported" {
                        throw DesktopError.invalid("keyboard input kinds require a keyboard mechanism")
                    }
                default:
                    throw DesktopError.invalid("unknown input kind")
                }
            }
        }
    }
}

public struct DesktopCreateRequest: Codable, Equatable, Sendable {
    public let width: Int
    public let height: Int
    public let scale: Double
    public let timeoutMS: Int64

    public init(width: Int, height: Int, scale: Double, timeoutMS: Int64) {
        self.width = width
        self.height = height
        self.scale = scale
        self.timeoutMS = timeoutMS
    }

    enum CodingKeys: String, CodingKey {
        case width, height, scale
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        guard (1...DesktopWire.maxPoints).contains(width),
              (1...DesktopWire.maxPoints).contains(height) else {
            throw DesktopError.invalid("desktop size is outside the supported range")
        }
        guard scale.isFinite, scale >= 1, scale <= DesktopWire.maxScale else {
            throw DesktopError.invalid("desktop scale is outside the supported range")
        }
        try DesktopWire.validateTimeout(timeoutMS, max: DesktopWire.maxCreateTimeoutMS)
    }

    public func validateResponse(_ response: DesktopCreateResponse) throws {
        try validate()
        try DesktopWire.validateHandle(response.desktop)
        guard DesktopWire.boundaries.contains(response.boundary) else {
            throw DesktopError.invalid("desktop boundary is unknown")
        }
        try validateDesktopDisplays(response.displays)
        try response.features.validate()
    }
}

public struct DesktopCreateResponse: Codable, Equatable, Sendable {
    public let desktop: String
    public let displays: [DesktopDisplayInfo]
    public let boundary: String
    public let features: DesktopFeatures

    public init(desktop: String, displays: [DesktopDisplayInfo], boundary: String, features: DesktopFeatures) {
        self.desktop = desktop
        self.displays = displays
        self.boundary = boundary
        self.features = features
    }
}

public struct DesktopHandleRequest: Codable, Equatable, Sendable {
    public let desktop: String

    public init(desktop: String) {
        self.desktop = desktop
    }

    public func validate() throws {
        try DesktopWire.validateHandle(desktop)
    }
}

public enum DesktopState: String, Codable, Equatable, Sendable {
    case running
    case ended
}

public struct DesktopDescribeResponse: Codable, Equatable, Sendable {
    public let displays: [DesktopDisplayInfo]
    public let features: DesktopFeatures
    public let state: String

    public init(displays: [DesktopDisplayInfo], features: DesktopFeatures, state: DesktopState) {
        self.displays = displays
        self.features = features
        self.state = state.rawValue
    }

    public func validate() throws {
        guard DesktopWire.states.contains(state) else {
            throw DesktopError.invalid("desktop state is unknown")
        }
        try validateDesktopDisplays(displays)
        try features.validate()
    }
}

public struct DesktopLaunchRequest: Codable, Equatable, Sendable {
    public let desktop: String
    public let argv: [String]
    public let environment: [String]
    public let timeoutMS: Int64

    public init(desktop: String, argv: [String], environment: [String], timeoutMS: Int64) {
        self.desktop = desktop
        self.argv = argv
        self.environment = environment
        self.timeoutMS = timeoutMS
    }

    enum CodingKeys: String, CodingKey {
        case desktop, argv, environment
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try DesktopWire.validateHandle(desktop)
        guard !argv.isEmpty, argv.count <= DesktopWire.maxArgs, !argv[0].isEmpty else {
            throw DesktopError.invalid("launch needs a program and bounded arguments")
        }
        for arg in argv {
            guard arg.utf8.count <= DesktopWire.maxArgBytes, !arg.utf8.contains(0) else {
                throw DesktopError.invalid("launch argument is too long or holds a NUL")
            }
        }
        guard environment.count <= DesktopWire.maxEnvNames else {
            throw DesktopError.invalid("launch environment exceeds limit")
        }
        var seen = Set<String>()
        for name in environment {
            try DesktopWire.validateEnvName(name)
            guard seen.insert(name).inserted else {
                throw DesktopError.invalid("duplicate launch environment name")
            }
        }
        try DesktopWire.validateTimeout(timeoutMS, max: DesktopWire.maxTimeoutMS)
    }
}

public struct DesktopLaunchResponse: Codable, Equatable, Sendable {
    public let pid: Int64
    public let processStartID: String

    public init(pid: Int64, processStartID: String) {
        self.pid = pid
        self.processStartID = processStartID
    }

    enum CodingKeys: String, CodingKey {
        case pid
        case processStartID = "process_start_id"
    }

    public func validate() throws {
        guard pid >= 1, pid <= Int64(Int32.max) else {
            throw DesktopError.invalid("launched process needs a valid PID")
        }
        guard !processStartID.isEmpty, processStartID.utf8.count <= DesktopWire.maxProcessStartIDBytes else {
            throw DesktopError.invalid("launched process needs a bounded process start ID")
        }
    }
}

public struct DesktopWindowsRequest: Codable, Equatable, Sendable {
    public let desktop: String
    public let limit: Int

    public init(desktop: String, limit: Int) {
        self.desktop = desktop
        self.limit = limit
    }

    public func validate() throws {
        try DesktopWire.validateHandle(desktop)
        guard (1...DesktopWire.maxWindows).contains(limit) else {
            throw DesktopError.invalid("windows limit is outside the supported range")
        }
    }

    public func validateResponse(_ response: DesktopWindowsResponse) throws {
        try validate()
        guard response.windows.count <= limit else {
            throw DesktopError.invalid("windows response exceeds limit")
        }
        var handles = Set<String>()
        var ids = Set<String>()
        for window in response.windows {
            try window.validate()
            guard handles.insert(window.window).inserted, ids.insert(window.id).inserted else {
                throw DesktopError.invalid("desktop windows must be unique")
            }
        }
    }
}

public struct DesktopWindow: Codable, Equatable, Sendable {
    public let window: String
    public let id: String
    public let pid: Int64
    public let processStartID: String
    public let bounds: DesktopBounds
    public let onScreen: Bool

    public init(window: String, id: String, pid: Int64, processStartID: String, bounds: DesktopBounds, onScreen: Bool) {
        self.window = window
        self.id = id
        self.pid = pid
        self.processStartID = processStartID
        self.bounds = bounds
        self.onScreen = onScreen
    }

    enum CodingKeys: String, CodingKey {
        case window, id, pid, bounds
        case processStartID = "process_start_id"
        case onScreen = "on_screen"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        window = try c.decode(String.self, forKey: .window)
        id = try c.decode(String.self, forKey: .id)
        pid = try c.decode(Int64.self, forKey: .pid)
        processStartID = try c.decodeIfPresent(String.self, forKey: .processStartID) ?? ""
        bounds = try c.decode(DesktopBounds.self, forKey: .bounds)
        onScreen = try c.decodeIfPresent(Bool.self, forKey: .onScreen) ?? false
    }

    public func validate() throws {
        try DesktopWire.validateHandle(window)
        guard id.hasPrefix("window:"), id.count > "window:".count else {
            throw DesktopError.invalid("a desktop window needs an observation ID")
        }
        guard pid >= 1, pid <= Int64(Int32.max),
              processStartID.utf8.count <= DesktopWire.maxProcessStartIDBytes else {
            throw DesktopError.invalid("a desktop window needs a valid process")
        }
        try bounds.validate()
    }
}

public struct DesktopWindowsResponse: Codable, Equatable, Sendable {
    public let windows: [DesktopWindow]

    public init(windows: [DesktopWindow]) {
        self.windows = windows
    }
}

public struct DesktopWaitRequest: Codable, Equatable, Sendable {
    public let desktop: String
    public let after: String
    public let events: [String]
    public let limit: Int
    public let timeoutMS: Int64

    public init(desktop: String, after: String, events: [String], limit: Int, timeoutMS: Int64) {
        self.desktop = desktop
        self.after = after
        self.events = events
        self.limit = limit
        self.timeoutMS = timeoutMS
    }

    enum CodingKeys: String, CodingKey {
        case desktop, after, events, limit
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try DesktopWire.validateHandle(desktop)
        guard after.utf8.count <= DesktopWire.maxCursorBytes else {
            throw DesktopError.invalid("wait cursor is too long")
        }
        guard !events.isEmpty else {
            throw DesktopError.invalid("wait needs the event kinds it wants")
        }
        var seen = Set<String>()
        for kind in events {
            guard DesktopWire.eventKinds.contains(kind), seen.insert(kind).inserted else {
                throw DesktopError.invalid("wait event kinds must be known and unique")
            }
        }
        guard (1...DesktopWire.maxEvents).contains(limit) else {
            throw DesktopError.invalid("wait limit is outside the supported range")
        }
        try DesktopWire.validateTimeout(timeoutMS, max: DesktopWire.maxTimeoutMS)
    }

    public func validateResponse(_ response: DesktopWaitResponse) throws {
        try validate()
        guard !response.cursor.isEmpty, response.cursor.utf8.count <= DesktopWire.maxCursorBytes else {
            throw DesktopError.invalid("wait must return a bounded cursor")
        }
        guard response.events.count <= limit else {
            throw DesktopError.invalid("wait returned more events than limit")
        }
        let requested = Set(events)
        for event in response.events {
            try event.validate()
            guard requested.contains(event.kind) else {
                throw DesktopError.invalid("wait returned an unrequested event kind")
            }
        }
    }
}

public struct DesktopEvent: Codable, Equatable, Sendable {
    public let kind: String
    public let window: String?
    public let bounds: DesktopBounds?
    public let regions: [DesktopBounds]?

    public init(kind: String, window: String? = nil, bounds: DesktopBounds? = nil, regions: [DesktopBounds]? = nil) {
        self.kind = kind
        self.window = window
        self.bounds = bounds
        self.regions = regions
    }

    public func validate() throws {
        switch kind {
        case "window-opened", "window-moved":
            guard let bounds else {
                throw DesktopError.invalid("\(kind) needs the window's bounds")
            }
            try bounds.validate()
        case "window-closed", "window-focused":
            guard bounds == nil else {
                throw DesktopError.invalid("\(kind) carries no bounds")
            }
        case "damage":
            guard window == nil, bounds == nil,
                  let regions, !regions.isEmpty, regions.count <= DesktopWire.maxRegions else {
                throw DesktopError.invalid("damage carries only a bounded list of regions")
            }
            for region in regions {
                try region.validate()
            }
            return
        default:
            throw DesktopError.invalid("event kind is unknown")
        }
        guard (regions ?? []).isEmpty else {
            throw DesktopError.invalid("\(kind) carries no regions")
        }
        guard let window else {
            throw DesktopError.invalid("\(kind) requires a window handle")
        }
        try DesktopWire.validateHandle(window)
    }
}

public struct DesktopWaitResponse: Codable, Equatable, Sendable {
    public let events: [DesktopEvent]
    public let cursor: String
    public let dropped: Bool?

    public init(events: [DesktopEvent], cursor: String, dropped: Bool? = nil) {
        self.events = events
        self.cursor = cursor
        self.dropped = dropped
    }
}

public struct DesktopDestroyResponse: Codable, Equatable, Sendable {
    public init() {}
}
