import Foundation

/// Portable pointer buttons for `ext.system.surface/v1` and `ext.system.surface.session/v1`.
public enum SurfacePointerButton: String, Codable, Sendable {
    case left, right, middle
}

/// A window-local or capture-local point with integer pixel coordinates.
public struct SurfacePoint: Codable, Equatable, Sendable {
    public let x: Int
    public let y: Int

    public init(x: Int, y: Int) {
        self.x = x
        self.y = y
    }
}

/// Portable input kinds shared by `ext.system.surface/v1` and `ext.system.surface.session/v1`.
public enum SurfaceInputKind: String, Codable, Equatable, Hashable, Sendable {
    case pointerMove = "pointer-move"
    case pointerClick = "pointer-click"
    case pointerDrag = "pointer-drag"
    case pointerScroll = "pointer-scroll"
    case keyboardText = "keyboard-text"
    case keyboardKey = "keyboard-key"
}

/// Stable wire error codes for `ext.system.surface.session/v1` and `ext.system.surface/v1`
/// validation (`tests/fixtures/system/codes.json`).
public enum SurfaceSessionError: Error, Equatable {
    case invalid(String)

    public var code: String { "invalid" }
}

/// Wire constants for `ext.system.surface.session/v1`.
public enum SurfaceSessionWire {
    public static let contractName = "ext.system.surface.session"
    public static let contractVersion = "v1"
    public static let protocolName = "\(contractName)/\(contractVersion)"

    public static let maxWindows = 256
    public static let maxTitleBytes = 1_024
    public static let maxPixels = 268_435_456
    public static let maxPNGBytes = 16 << 20
    public static let maxTimeoutMS = 30_000
    public static let maxTextRunes = 1_000_000
    public static let maxAXDepth = 64
    public static let maxAXElements = 512
    public static let maxAXStringBytes = 1 << 20

    public static let validOperationErrorCodes: Set<String> = [
        "invalid", "denied", "unsupported", "stale", "not_focused",
        "limit", "timeout", "unavailable", "canceled",
    ]

    /// The text an app gave its window as a wire title: one line of at most `maxTitleBytes`, or nil
    /// when nothing is left of it.
    public static func title(_ text: String) -> String? {
        var line = "", bytes = 0
        for scalar in text.unicodeScalars {
            let kept: Unicode.Scalar = scalar.properties.generalCategory == .control ? " " : scalar
            bytes += UTF8.width(kept)
            if bytes > maxTitleBytes { break }
            line.unicodeScalars.append(kept)
        }
        line = line.trimmingCharacters(in: .whitespaces)
        return line.isEmpty ? nil : line
    }

    /// Checks that a session handle is a canonical 36-character lowercase UUID.
    public static func validateHandle(_ handle: String) throws {
        let bytes = Array(handle.utf8)
        guard bytes.count == 36 else {
            throw SurfaceSessionError.invalid("session handle must be a lowercase UUID")
        }
        for i in 0..<36 {
            let b = bytes[i]
            if i == 8 || i == 13 || i == 18 || i == 23 {
                guard b == 45 else { throw SurfaceSessionError.invalid("session handle must be a lowercase UUID") }
            } else {
                let digit = b >= 48 && b <= 57
                let lowerHex = b >= 97 && b <= 102
                guard digit || lowerHex else {
                    throw SurfaceSessionError.invalid("session handle must be a lowercase UUID")
                }
            }
        }
    }

    public static func validateAXName(_ name: String) throws {
        guard name.hasPrefix("AX"), name.utf8.count <= 128 else {
            throw SurfaceSessionError.invalid("invalid accessibility attribute or action name")
        }
        for scalar in name.unicodeScalars {
            switch scalar.value {
            case 0x00, 0x0A, 0x0B, 0x0C, 0x0D, 0x85, 0x2028, 0x2029:
                throw SurfaceSessionError.invalid("invalid accessibility attribute or action name")
            default:
                break
            }
        }
    }

    /// Reads width and height from a PNG IHDR chunk without requiring platform image APIs.
    static func pngDimensions(_ data: Data) -> (width: Int, height: Int)? {
        let signature: [UInt8] = [137, 80, 78, 71, 13, 10, 26, 10]
        guard data.count >= 24 else { return nil }
        let bytes = [UInt8](data.prefix(24))
        guard Array(bytes[0..<8]) == signature else { return nil }
        // Chunk length (4 bytes) + "IHDR" (4 bytes) + width (4 bytes BE) + height (4 bytes BE).
        guard bytes[12] == 0x49, bytes[13] == 0x48, bytes[14] == 0x44, bytes[15] == 0x52 else { return nil }
        let width = (UInt32(bytes[16]) << 24) | (UInt32(bytes[17]) << 16) | (UInt32(bytes[18]) << 8) | UInt32(bytes[19])
        let height = (UInt32(bytes[20]) << 24) | (UInt32(bytes[21]) << 16) | (UInt32(bytes[22]) << 8) | UInt32(bytes[23])
        return (Int(width), Int(height))
    }
}

public struct SurfaceSessionDiscoverRequest: Codable, Equatable, Sendable {
    public let pid: Int64
    public let limit: Int
    /// Asks for what each window calls itself, which can name a person's documents.
    public let includeTitles: Bool?

    private enum CodingKeys: String, CodingKey {
        case pid, limit
        case includeTitles = "include_titles"
    }

    public init(pid: Int64, limit: Int, includeTitles: Bool? = nil) {
        self.pid = pid
        self.limit = limit
        self.includeTitles = includeTitles
    }

    public func validate() throws {
        guard pid >= 1, pid <= Int64(Int32.max), (1...SurfaceSessionWire.maxWindows).contains(limit) else {
            throw SurfaceSessionError.invalid("discovery PID or limit is outside the supported range")
        }
    }

    public func validateResponse(_ response: SurfaceSessionDiscoverResponse) throws {
        try validate()
        guard response.windows.count <= limit else {
            throw SurfaceSessionError.invalid("discovery must return a bounded window array")
        }
        var handles = Set<String>()
        var ids = Set<String>()
        for window in response.windows {
            try window.validate()
            guard window.pid == pid, handles.insert(window.window).inserted, ids.insert(window.id).inserted else {
                throw SurfaceSessionError.invalid("discovered windows must be unique and belong to the requested process")
            }
            guard window.title == nil || includeTitles == true else {
                throw SurfaceSessionError.invalid("discovery returned a window title that was not requested")
            }
        }
    }
}

public struct SurfaceSessionWindow: Codable, Equatable, Sendable {
    public let window: String
    public let id: String
    public let pid: Int64
    public let bounds: SurfaceBounds
    /// The app's own text, for a person to read. It identifies nothing, and is nil when the caller did
    /// not ask for it, the window has none or the guest may not read it.
    public let title: String?

    public init(window: String, id: String, pid: Int64, bounds: SurfaceBounds, title: String? = nil) {
        self.window = window
        self.id = id
        self.pid = pid
        self.bounds = bounds
        self.title = title
    }

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        guard id.hasPrefix("window:"), id.count > "window:".count else {
            throw SurfaceSessionError.invalid("a discovered window needs an observation ID")
        }
        guard pid >= 1, pid <= Int64(Int32.max) else {
            throw SurfaceSessionError.invalid("a discovered window needs a valid PID")
        }
        guard bounds.width > 0, bounds.height > 0 else {
            throw SurfaceSessionError.invalid("window bounds must be positive")
        }
        if let title {
            guard title.utf8.count <= SurfaceSessionWire.maxTitleBytes,
                  !title.unicodeScalars.contains(where: { $0.properties.generalCategory == .control }) else {
                throw SurfaceSessionError.invalid("a window title is one line of at most 1024 bytes")
            }
        }
    }
}

public struct SurfaceSessionDiscoverResponse: Codable, Equatable, Sendable {
    public let windows: [SurfaceSessionWindow]

    public init(windows: [SurfaceSessionWindow]) {
        self.windows = windows
    }
}

public struct SurfaceSessionWindowRequest: Codable, Equatable, Sendable {
    public let window: String

    public init(window: String) {
        self.window = window
    }

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
    }
}

public enum SurfaceSessionFeatureStatus: String, Codable, Equatable, Sendable {
    case available
    case denied
    case unsupported
}

public struct SurfaceSessionFeatures: Codable, Equatable, Sendable {
    public let capture: String
    public let pointer: String
    public let keyboard: String
    public let accessibility: String
    public let inputKinds: [String]?

    public init(
        capture: SurfaceSessionFeatureStatus,
        pointer: SurfaceSessionFeatureStatus,
        keyboard: SurfaceSessionFeatureStatus,
        accessibility: SurfaceSessionFeatureStatus,
        inputKinds: [SurfaceInputKind]? = nil
    ) {
        self.capture = capture.rawValue
        self.pointer = pointer.rawValue
        self.keyboard = keyboard.rawValue
        self.accessibility = accessibility.rawValue
        self.inputKinds = inputKinds?.map(\.rawValue)
    }

    enum CodingKeys: String, CodingKey {
        case capture, pointer, keyboard, accessibility
        case inputKinds = "input_kinds"
    }

    public func validate() throws {
        guard let captureStatus = SurfaceSessionFeatureStatus(rawValue: capture),
              let pointerStatus = SurfaceSessionFeatureStatus(rawValue: pointer),
              let keyboardStatus = SurfaceSessionFeatureStatus(rawValue: keyboard),
              let _ = SurfaceSessionFeatureStatus(rawValue: accessibility) else {
            throw SurfaceSessionError.invalid("window feature status is unknown")
        }
        _ = captureStatus
        if let inputKinds {
            var seen = Set<SurfaceInputKind>()
            for raw in inputKinds {
                guard let kind = SurfaceInputKind(rawValue: raw), seen.insert(kind).inserted else {
                    throw SurfaceSessionError.invalid("unknown or duplicate supported input kind")
                }
                switch kind {
                case .pointerMove, .pointerClick, .pointerDrag, .pointerScroll:
                    if pointerStatus == .unsupported {
                        throw SurfaceSessionError.invalid("pointer input kinds require a pointer mechanism")
                    }
                case .keyboardText, .keyboardKey:
                    if keyboardStatus == .unsupported {
                        throw SurfaceSessionError.invalid("keyboard input kinds require a keyboard mechanism")
                    }
                }
            }
        }
    }
}

public struct SurfaceSessionWindowDescription: Codable, Equatable, Sendable {
    public let window: String
    public let id: String
    public let pid: Int64
    public let bounds: SurfaceBounds
    public let features: SurfaceSessionFeatures

    public func validate() throws {
        try SurfaceSessionWindow(window: window, id: id, pid: pid, bounds: bounds).validate()
        try features.validate()
    }
}

public struct SurfaceSessionCaptureRequest: Codable, Equatable, Sendable {
    public let window: String
    public let maxPixels: Int
    public let maxBytes: Int
    public let timeoutMS: Int64

    enum CodingKeys: String, CodingKey {
        case window
        case maxPixels = "max_pixels"
        case maxBytes = "max_bytes"
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        guard (1...SurfaceSessionWire.maxPixels).contains(maxPixels),
              (1...SurfaceSessionWire.maxPNGBytes).contains(maxBytes),
              (1...Int64(SurfaceSessionWire.maxTimeoutMS)).contains(timeoutMS) else {
            throw SurfaceSessionError.invalid("capture limits are outside the supported range")
        }
    }

    public func validateResponse(_ response: SurfaceSessionCaptureResponse) throws {
        try validate()
        guard response.window == window else {
            throw SurfaceSessionError.invalid("capture response names a different window")
        }
        try SurfaceSessionWire.validateHandle(response.capture)
        guard response.geometry.bounds.width > 0, response.geometry.bounds.height > 0 else {
            throw SurfaceSessionError.invalid("capture geometry bounds must be positive")
        }
        let image = response.image
        guard image.format == "image/png", image.width >= 1, image.height >= 1, !image.data.isEmpty else {
            throw SurfaceSessionError.invalid("capture must contain a PNG image and positive pixel dimensions")
        }
        guard image.width == response.geometry.pixelWidth, image.height == response.geometry.pixelHeight else {
            throw SurfaceSessionError.invalid("capture geometry does not match the image dimensions")
        }
        guard image.width <= maxPixels / image.height, image.data.count <= maxBytes else {
            throw SurfaceSessionError.invalid("capture response exceeds the requested limits")
        }
        guard let dimensions = SurfaceSessionWire.pngDimensions(image.data),
              dimensions.width == image.width, dimensions.height == image.height else {
            throw SurfaceSessionError.invalid("capture PNG header does not match the image dimensions")
        }
    }
}

public struct SurfaceSessionCaptureGeometry: Codable, Equatable, Sendable {
    public let bounds: SurfaceBounds
    public let pixelWidth: Int
    public let pixelHeight: Int

    enum CodingKeys: String, CodingKey {
        case bounds
        case pixelWidth = "pixel_width"
        case pixelHeight = "pixel_height"
    }
}

public struct SurfaceSessionImage: Codable, Equatable, Sendable {
    public let format: String
    public let width: Int
    public let height: Int
    public let data: Data
}

public struct SurfaceSessionCaptureResponse: Codable, Equatable, Sendable {
    public let window: String
    public let capture: String
    public let geometry: SurfaceSessionCaptureGeometry
    public let image: SurfaceSessionImage
}

/// Wire input payload shared by `ext.system.surface/v1` and `ext.system.surface.session/v1`.
public struct SurfaceWireInput: Codable, Equatable, Sendable {
    public let kind: String
    public let point: SurfacePoint?
    public let end: SurfacePoint?
    public let button: String?
    public let deltaX: Int?
    public let deltaY: Int?
    public let text: String?
    public let key: String?
    public let modifiers: [String]?

    enum CodingKeys: String, CodingKey {
        case kind, point, end, button, text, key, modifiers
        case deltaX = "delta_x"
        case deltaY = "delta_y"
    }

    public func validate(maxTextRunes: Int, requireExplicitPoints: Bool) throws {
        guard let parsedKind = SurfaceInputKind(rawValue: kind) else {
            throw SurfaceSessionError.invalid("unsupported surface input kind")
        }
        func checkPoint(_ value: SurfacePoint?, required: Bool) throws {
            if let value {
                guard value.x >= 0, value.y >= 0 else {
                    throw SurfaceSessionError.invalid("surface coordinates must not be negative")
                }
            } else if required {
                throw SurfaceSessionError.invalid("pointer input requires a point")
            }
        }
        switch parsedKind {
        case .pointerMove:
            try checkPoint(point, required: requireExplicitPoints)
        case .pointerClick:
            try checkPoint(point, required: requireExplicitPoints)
            let normalized = (button ?? "").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            if !normalized.isEmpty, SurfacePointerButton(rawValue: normalized) == nil {
                throw SurfaceSessionError.invalid("unsupported pointer button")
            }
        case .pointerDrag:
            try checkPoint(point, required: requireExplicitPoints)
            try checkPoint(end, required: requireExplicitPoints)
        case .pointerScroll:
            try checkPoint(point, required: requireExplicitPoints)
            let dx = deltaX ?? 0
            let dy = deltaY ?? 0
            guard (-1_000_000...1_000_000).contains(dx), (-1_000_000...1_000_000).contains(dy) else {
                throw SurfaceSessionError.invalid("scroll delta exceeds library bounds")
            }
        case .keyboardText:
            guard let text, !text.isEmpty, text.unicodeScalars.count <= maxTextRunes else {
                throw SurfaceSessionError.invalid("keyboard text is empty or exceeds limit")
            }
        case .keyboardKey:
            let normalizedKey = (key ?? "").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard !normalizedKey.isEmpty else {
                throw SurfaceSessionError.invalid("keyboard key must not be empty")
            }
            let allowed: Set<String> = ["command", "control", "alt", "shift"]
            var seen = Set<String>()
            for raw in modifiers ?? [] {
                let modifier = raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
                guard allowed.contains(modifier), seen.insert(modifier).inserted else {
                    throw SurfaceSessionError.invalid("unsupported or duplicate keyboard modifier")
                }
            }
        }
    }
}

public struct SurfaceSessionInputRequest: Codable, Equatable, Sendable {
    public let window: String
    public let capture: String
    public let input: SurfaceWireInput
    public let maxTextRunes: Int
    public let timeoutMS: Int64

    enum CodingKeys: String, CodingKey {
        case window, capture, input
        case maxTextRunes = "max_text_runes"
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        try SurfaceSessionWire.validateHandle(capture)
        guard (1...SurfaceSessionWire.maxTextRunes).contains(maxTextRunes),
              (1...Int64(SurfaceSessionWire.maxTimeoutMS)).contains(timeoutMS) else {
            throw SurfaceSessionError.invalid("input limits are outside the supported range")
        }
        try input.validate(maxTextRunes: maxTextRunes, requireExplicitPoints: true)
    }
}

/// Wire request for stateless `ext.system.surface/v1` capture.
public struct SurfaceControlCaptureRequest: Codable, Equatable, Sendable {
    public let target: WindowInfo
    public let maxPixels: Int
    public let maxBytes: Int
    public let timeoutMS: Int64

    enum CodingKeys: String, CodingKey {
        case target
        case maxPixels = "max_pixels"
        case maxBytes = "max_bytes"
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try validateControlTarget(target)
        guard (1...SurfaceSessionWire.maxPixels).contains(maxPixels),
              (1...(1 << 30)).contains(maxBytes),
              (1...3_600_000).contains(timeoutMS) else {
            throw SurfaceSessionError.invalid("invalid surface capture limits")
        }
    }
}

/// Wire request for stateless `ext.system.surface/v1` input.
public struct SurfaceControlInputRequest: Codable, Equatable, Sendable {
    public let target: WindowInfo
    public let input: SurfaceWireInput
    public let maxTextRunes: Int
    public let timeoutMS: Int64

    enum CodingKeys: String, CodingKey {
        case target, input
        case maxTextRunes = "max_text_runes"
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try validateControlTarget(target)
        guard (1...SurfaceSessionWire.maxTextRunes).contains(maxTextRunes),
              (1...3_600_000).contains(timeoutMS) else {
            throw SurfaceSessionError.invalid("invalid surface input limits")
        }
        try input.validate(maxTextRunes: maxTextRunes, requireExplicitPoints: false)
    }
}

private func validateControlTarget(_ target: WindowInfo) throws {
    guard target.id.hasPrefix("window:"), target.pid > 0, !target.processStartID.isEmpty,
          target.bounds.width > 0, target.bounds.height > 0 else {
        throw SurfaceSessionError.invalid("invalid surface target")
    }
}

/// Tagged plain-data Accessibility value in `ext.system.surface.session/v1`.
public enum SurfaceSessionAXValue: Equatable, Sendable, Decodable {
    case string(String)
    case boolean(Bool)
    case number(Double)
    case point(x: Double, y: Double)
    case size(width: Double, height: Double)
    case range(location: Int, length: Int)

    private enum CodingKeys: String, CodingKey {
        case kind, value, x, y, width, height, location, length
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let kind = try c.decode(String.self, forKey: .kind)
        let hasValue = c.contains(.value)
        let hasPoint = c.contains(.x) || c.contains(.y)
        let hasSize = c.contains(.width) || c.contains(.height)
        let hasRange = c.contains(.location) || c.contains(.length)
        switch kind {
        case "string":
            guard hasValue, !hasPoint, !hasSize, !hasRange,
                  !(try c.decodeNil(forKey: .value)) else {
                throw SurfaceSessionError.invalid("accessibility string value is invalid")
            }
            let text = try c.decode(String.self, forKey: .value)
            guard text.utf8.count <= SurfaceSessionWire.maxAXStringBytes else {
                throw SurfaceSessionError.invalid("accessibility string exceeds limit")
            }
            self = .string(text)
        case "boolean":
            guard hasValue, !hasPoint, !hasSize, !hasRange,
                  !(try c.decodeNil(forKey: .value)) else {
                throw SurfaceSessionError.invalid("accessibility boolean value is invalid")
            }
            self = .boolean(try c.decode(Bool.self, forKey: .value))
        case "number":
            guard hasValue, !hasPoint, !hasSize, !hasRange,
                  !(try c.decodeNil(forKey: .value)) else {
                throw SurfaceSessionError.invalid("accessibility number value is invalid")
            }
            // Reject booleans encoded as numbers by checking Bool decoding first.
            if (try? c.decode(Bool.self, forKey: .value)) != nil {
                throw SurfaceSessionError.invalid("accessibility number cannot be boolean")
            }
            let number = try c.decode(Double.self, forKey: .value)
            guard number.isFinite else {
                throw SurfaceSessionError.invalid("accessibility number must be finite")
            }
            self = .number(number)
        case "point":
            guard !hasValue, !hasSize, !hasRange else {
                throw SurfaceSessionError.invalid("accessibility point has extra fields")
            }
            let x = try c.decode(Double.self, forKey: .x)
            let y = try c.decode(Double.self, forKey: .y)
            guard x.isFinite, y.isFinite else {
                throw SurfaceSessionError.invalid("accessibility point must be finite")
            }
            self = .point(x: x, y: y)
        case "size":
            guard !hasValue, !hasPoint, !hasRange else {
                throw SurfaceSessionError.invalid("accessibility size has extra fields")
            }
            let width = try c.decode(Double.self, forKey: .width)
            let height = try c.decode(Double.self, forKey: .height)
            guard width.isFinite, height.isFinite else {
                throw SurfaceSessionError.invalid("accessibility size must be finite")
            }
            self = .size(width: width, height: height)
        case "range":
            guard !hasValue, !hasPoint, !hasSize else {
                throw SurfaceSessionError.invalid("accessibility range has extra fields")
            }
            let location = try c.decode(Int.self, forKey: .location)
            let length = try c.decode(Int.self, forKey: .length)
            self = .range(location: location, length: length)
        default:
            throw SurfaceSessionError.invalid("unknown accessibility value kind")
        }
    }
}

public struct SurfaceSessionAXObserveRequest: Codable, Equatable, Sendable {
    public let window: String
    public let maxElements: Int
    public let maxDepth: Int
    public let includeText: Bool
    public let timeoutMS: Int64

    enum CodingKeys: String, CodingKey {
        case window
        case maxElements = "max_elements"
        case maxDepth = "max_depth"
        case includeText = "include_text"
        case timeoutMS = "timeout_ms"
    }

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        guard (1...SurfaceSessionWire.maxAXElements).contains(maxElements),
              (1...SurfaceSessionWire.maxAXDepth).contains(maxDepth),
              (1...Int64(SurfaceSessionWire.maxTimeoutMS)).contains(timeoutMS) else {
            throw SurfaceSessionError.invalid("accessibility observation limits are outside the supported range")
        }
    }

    public func validateResponse(_ response: SurfaceSessionAXObserveResponse) throws {
        try validate()
        guard response.status.state == "complete" || response.status.state == "partial",
              response.status.reason == nil else {
            throw SurfaceSessionError.invalid("accessibility observation status must be complete or partial")
        }
        guard !response.elements.isEmpty, response.elements.count <= maxElements else {
            throw SurfaceSessionError.invalid("accessibility observation must return a bounded tree")
        }
        var parents: [String: String] = [:]
        var roots = 0
        for element in response.elements {
            try SurfaceSessionWire.validateHandle(element.element)
            guard parents[element.element] == nil else {
                throw SurfaceSessionError.invalid("duplicate accessibility element handle")
            }
            if let parent = element.parent {
                try SurfaceSessionWire.validateHandle(parent)
                guard parent != element.element else {
                    throw SurfaceSessionError.invalid("accessibility element cannot be its own parent")
                }
                parents[element.element] = parent
            } else {
                roots += 1
                parents[element.element] = ""
            }
            guard element.attributes.count <= 256 else {
                throw SurfaceSessionError.invalid("accessibility attributes exceed bound")
            }
            for name in element.attributes.keys {
                try SurfaceSessionWire.validateAXName(name)
            }
            for names in [element.actions, element.writableAttributes] {
                guard names.count <= 256 else {
                    throw SurfaceSessionError.invalid("accessibility capability names exceed bound")
                }
                for name in names {
                    try SurfaceSessionWire.validateAXName(name)
                }
            }
        }
        guard roots == 1 else {
            throw SurfaceSessionError.invalid("accessibility observation must contain one root")
        }
        for (_, initialParent) in parents {
            var parent = initialParent
            var depth = 1
            while !parent.isEmpty {
                guard let next = parents[parent], depth <= maxDepth else {
                    throw SurfaceSessionError.invalid("accessibility parents must form a bounded tree")
                }
                parent = next
                depth += 1
            }
        }
    }
}

public struct SurfaceSessionAXElement: Decodable, Equatable, Sendable {
    public let element: String
    public let parent: String?
    public let attributes: [String: SurfaceSessionAXValue]
    public let actions: [String]
    public let writableAttributes: [String]

    enum CodingKeys: String, CodingKey {
        case element, parent, attributes, actions
        case writableAttributes = "writable_attributes"
    }
}

public struct SurfaceSessionAXObserveResponse: Decodable, Equatable, Sendable {
    public let status: SurfaceCollectionStatus
    public let elements: [SurfaceSessionAXElement]
}

public struct SurfaceSessionAXReadRequest: Codable, Equatable, Sendable {
    public let window: String
    public let element: String
    public let attribute: String

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        try SurfaceSessionWire.validateHandle(element)
        try SurfaceSessionWire.validateAXName(attribute)
    }
}

public struct SurfaceSessionAXReadResponse: Decodable, Equatable, Sendable {
    public let value: SurfaceSessionAXValue?

    public func validate() throws {
        // Decoding already validates the tagged value when non-null.
        _ = value
    }
}

public struct SurfaceSessionAXSetRequest: Decodable, Equatable, Sendable {
    public let window: String
    public let element: String
    public let attribute: String
    public let value: SurfaceSessionAXValue

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        try SurfaceSessionWire.validateHandle(element)
        try SurfaceSessionWire.validateAXName(attribute)
        switch value {
        case .point(let x, let y):
            guard abs(x) <= 1_000_000, abs(y) <= 1_000_000 else {
                throw SurfaceSessionError.invalid("accessibility point is outside the writable range")
            }
        case .size(let width, let height):
            guard width > 0, height > 0, width <= 100_000, height <= 100_000 else {
                throw SurfaceSessionError.invalid("accessibility size is outside the writable range")
            }
        case .range(let location, let length):
            guard location >= 0, length >= 0, location <= 1_000_000 - length else {
                throw SurfaceSessionError.invalid("accessibility text range is outside the writable range")
            }
        case .string, .boolean, .number:
            break
        }
    }
}

public struct SurfaceSessionAXPerformRequest: Codable, Equatable, Sendable {
    public let window: String
    public let element: String
    public let action: String

    public func validate() throws {
        try SurfaceSessionWire.validateHandle(window)
        try SurfaceSessionWire.validateHandle(element)
        try SurfaceSessionWire.validateAXName(action)
    }
}
