import Foundation

#if os(macOS)
import AppKit
import ApplicationServices
import CoreGraphics
import ScreenCaptureKit

public enum SurfaceControlError: Error, Equatable {
    case invalidLimit
    case invalidInput
    case permissionDenied
    case staleReference
    case notFocused
    case captureTooLarge
    case nativeFailure
    /// The system cannot deliver the input to the selected window itself (code `unsupported`).
    /// The controller refuses rather than fall back to display-wide input.
    case unsupported
    /// A capture ran past `SurfaceCaptureOptions.timeout` (code `timeout`).
    case timeout
    /// The task running a capture was canceled (code `canceled`).
    case canceled

    /// Throws the error of a bound that has stopped.
    static func check(_ bound: ObservationBound) throws {
        switch bound.stop {
        case .timeout?: throw SurfaceControlError.timeout
        case .canceled?: throw SurfaceControlError.canceled
        case nil: return
        }
    }

    /// Awaits a native call under the bound, as `timeout`, `canceled` or `nativeFailure`.
    static func race<T>(_ bound: ObservationBound, _ body: @escaping () async throws -> T) async throws -> T {
        do {
            return try await bound.race(body)
        } catch let stopped as ObservationBound.Stopped {
            throw stopped.stop == .timeout ? SurfaceControlError.timeout : SurfaceControlError.canceled
        } catch {
            throw SurfaceControlError.nativeFailure
        }
    }
}

/// Bounds one window capture, as Go's `surface.CaptureOptions`: 16 777 216 pixels, 16 MiB and five
/// seconds by default. The timeout is above zero and at most an hour; a capture that runs past it,
/// or whose task is canceled, throws `SurfaceControlError.timeout` or `.canceled`.
public struct SurfaceCaptureOptions: Equatable, Sendable {
    public let maxPixels: Int
    public let maxBytes: Int
    public let timeout: TimeInterval

    public init(maxPixels: Int = 16_777_216, maxBytes: Int = 16 * 1_024 * 1_024, timeout: TimeInterval = 5) throws {
        guard (1...268_435_456).contains(maxPixels), (1...(1 << 30)).contains(maxBytes), ObservationBound.valid(timeout) else {
            throw SurfaceControlError.invalidLimit
        }
        self.maxPixels = maxPixels
        self.maxBytes = maxBytes
        self.timeout = timeout
    }
}

public struct SurfaceCapture: Codable, Equatable, Sendable {
    public let format: String
    public let width: Int
    public let height: Int
    public let data: Data

    public init(format: String, width: Int, height: Int, data: Data) {
        self.format = format
        self.width = width
        self.height = height
        self.data = data
    }
}

public struct SurfaceControlOptions: Equatable, Sendable {
    public let maxTextLength: Int

    public init(maxTextLength: Int = 4_096) throws {
        guard (1...1_000_000).contains(maxTextLength) else {
            throw SurfaceControlError.invalidLimit
        }
        self.maxTextLength = maxTextLength
    }
}

public enum SurfacePointerButton: String, Codable, Sendable {
    case left, right, middle
}

public struct SurfacePoint: Codable, Equatable, Sendable {
    public let x: Int
    public let y: Int

    public init(x: Int, y: Int) {
        self.x = x
        self.y = y
    }
}

/// Local capture and atomic pointer/keyboard primitives for observed macOS
/// windows. It owns no allowlist, approval UI, remote protocol, or long-lived
/// input session. Every call revalidates the opaque surface and process start.
@MainActor
public final class SystemSurfaceController {
    private struct NativeWindow {
        let info: WindowInfo
        let windowID: CGWindowID
    }

    private let options: SurfaceControlOptions
    private let processStart: ((Int) -> String?)?

    public init(options: SurfaceControlOptions = try! SurfaceControlOptions(),
                processStart: ((Int) -> String?)? = nil) {
        self.options = options
        self.processStart = processStart
    }

    @available(macOS 14.0, *)
    public func capture(
        window: WindowInfo,
        options: SurfaceCaptureOptions = try! SurfaceCaptureOptions()
    ) async throws -> SurfaceCapture {
        let bound = ObservationBound(timeout: options.timeout)
        try SurfaceControlError.check(bound)
        guard CGPreflightScreenCaptureAccess() else { throw SurfaceControlError.permissionDenied }
        let native = try requireWindow(window)
        let content = try await SurfaceControlError.race(bound) {
            try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: true)
        }
        guard let captureWindow = content.windows.first(where: { $0.windowID == native.windowID }) else {
            throw SurfaceControlError.staleReference
        }
        let filter = SCContentFilter(desktopIndependentWindow: captureWindow)
        let scale = Double(filter.pointPixelScale)
        let width = max(1, Int(ceil(filter.contentRect.width * scale)))
        let height = max(1, Int(ceil(filter.contentRect.height * scale)))
        guard width <= options.maxPixels / height else { throw SurfaceControlError.captureTooLarge }
        let configuration = SCStreamConfiguration()
        configuration.width = width
        configuration.height = height
        configuration.captureResolution = .best
        let image = try await SurfaceControlError.race(bound) {
            try await SCScreenshotManager.captureImage(contentFilter: filter, configuration: configuration)
        }
        try SurfaceControlError.check(bound)
        _ = try requireWindow(window)
        let bitmap = NSBitmapImageRep(cgImage: image)
        guard let data = bitmap.representation(using: .png, properties: [:]) else {
            throw SurfaceControlError.nativeFailure
        }
        guard data.count <= options.maxBytes else { throw SurfaceControlError.captureTooLarge }
        return SurfaceCapture(format: "image/png", width: image.width, height: image.height, data: data)
    }

    /// Moves the pointer over the selected window to a window-local point. The event names the
    /// window and its window-local point, as `click` describes; when it cannot it throws
    /// `unsupported`.
    public func move(window: WindowInfo, x: Int, y: Int) throws {
        let native = try requireFocusedWindow(window)
        let location = try point(native.info, x: x, y: y)
        guard let event = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                  mouseCursorPosition: location, mouseButton: .left) else {
            throw SurfaceControlError.nativeFailure
        }
        try post([(event, CGPoint(x: x, y: y))], to: native)
    }

    /// Clicks the selected window at a window-local point. The window must be the focused window
    /// of the frontmost application, so the click is never spent activating it; otherwise it
    /// throws `notFocused`. Each event names the window and its window-local point, which AppKit
    /// needs to route an event posted to a process to that window; when the event cannot carry
    /// them it throws `unsupported`.
    public func click(window: WindowInfo, x: Int, y: Int, button: SurfacePointerButton = .left) throws {
        let native = try requireFocusedWindow(window)
        try requireFrontmost(native.info.pid)
        let location = try point(native.info, x: x, y: y)
        let local = CGPoint(x: x, y: y)
        let resolved: (CGMouseButton, CGEventType, CGEventType)
        switch button {
        case .left: resolved = (.left, .leftMouseDown, .leftMouseUp)
        case .right: resolved = (.right, .rightMouseDown, .rightMouseUp)
        case .middle: resolved = (.center, .otherMouseDown, .otherMouseUp)
        }
        guard let down = CGEvent(mouseEventSource: nil, mouseType: resolved.1,
                                 mouseCursorPosition: location, mouseButton: resolved.0),
              let up = CGEvent(mouseEventSource: nil, mouseType: resolved.2,
                               mouseCursorPosition: location, mouseButton: resolved.0) else {
            throw SurfaceControlError.nativeFailure
        }
        down.setIntegerValueField(.mouseEventClickState, value: 1)
        up.setIntegerValueField(.mouseEventClickState, value: 1)
        try post([(down, local), (up, local)], to: native)
    }

    /// Addresses each event to the window at its window-local point and posts them to the
    /// window's process. It builds them all before posting any, so a refusal sends nothing.
    private func post(_ events: [(CGEvent, CGPoint)], to native: NativeWindow) throws {
        let windowed = try events.map { try Self.windowed($0.0, window: native.windowID, local: $0.1) }
        for event in windowed {
            event.postToPid(pid_t(native.info.pid))
        }
    }

    /// The CGEvent field AppKit reads as `NSEvent.windowNumber`; CGEventField does not name it.
    nonisolated static let windowNumberField = CGEventField(rawValue: 51)!

    /// The tag of the window-local point in a serialized mouse event: the point AppKit reads as
    /// `NSEvent.locationInWindow`, measured from the window's top-left corner in points. An event
    /// posted to a process with neither is delivered to no window (`windowNumber` 0), and setting
    /// `CGEvent.location` resets the point to (-1, -1).
    private nonisolated static let windowPointTag: [UInt8] = [0x00, 0x02, 0xc0, 0x39]

    /// Returns a copy of a mouse event addressed to a window at a window-local point. It throws
    /// `unsupported` when the serialized event does not hold exactly one window point to set.
    nonisolated static func windowed(_ event: CGEvent, window: CGWindowID, local: CGPoint) throws -> CGEvent {
        event.setIntegerValueField(windowNumberField, value: Int64(window))
        guard let data = event.data as Data? else { throw SurfaceControlError.unsupported }
        var bytes = [UInt8](data)
        let tag = windowPointTag
        let width = tag.count + 8
        var offsets: [Int] = []
        if bytes.count >= width {
            for offset in 0...(bytes.count - width) where bytes[offset..<offset + tag.count].elementsEqual(tag) {
                offsets.append(offset)
            }
        }
        guard offsets.count == 1 else { throw SurfaceControlError.unsupported }
        var offset = offsets[0] + tag.count
        for value in [Float(local.x), Float(local.y)] {
            withUnsafeBytes(of: value.bitPattern.bigEndian) { raw in
                for byte in raw {
                    bytes[offset] = byte
                    offset += 1
                }
            }
        }
        guard let windowed = CGEvent(withDataAllocator: nil, data: Data(bytes) as CFData),
              windowed.getIntegerValueField(windowNumberField) == Int64(window),
              windowed.location == event.location else {
            throw SurfaceControlError.unsupported
        }
        return windowed
    }

    /// Drags with the left button between two window-local points of the selected window. Like
    /// `click`, it needs the focused window of the frontmost application (`notFocused`) and
    /// events that can name the window (`unsupported`).
    public func drag(window: WindowInfo, from: SurfacePoint, to: SurfacePoint) throws {
        let native = try requireFocusedWindow(window)
        try requireFrontmost(native.info.pid)
        let start = try point(native.info, x: from.x, y: from.y)
        let end = try point(native.info, x: to.x, y: to.y)
        guard let down = CGEvent(mouseEventSource: nil, mouseType: .leftMouseDown,
                                 mouseCursorPosition: start, mouseButton: .left),
              let dragged = CGEvent(mouseEventSource: nil, mouseType: .leftMouseDragged,
                                    mouseCursorPosition: end, mouseButton: .left),
              let up = CGEvent(mouseEventSource: nil, mouseType: .leftMouseUp,
                               mouseCursorPosition: end, mouseButton: .left) else {
            throw SurfaceControlError.nativeFailure
        }
        down.setIntegerValueField(.mouseEventClickState, value: 1)
        up.setIntegerValueField(.mouseEventClickState, value: 1)
        let first = CGPoint(x: from.x, y: from.y)
        let last = CGPoint(x: to.x, y: to.y)
        try post([(down, first), (dragged, last), (up, last)], to: native)
    }

    /// Scrolls the selected window at a window-local point. The event names the window and its
    /// window-local point, as `click` describes; when it cannot it throws `unsupported`.
    public func scroll(window: WindowInfo, x: Int, y: Int, deltaX: Int = 0, deltaY: Int) throws {
        let native = try requireFocusedWindow(window)
        let location = try point(native.info, x: x, y: y)
        guard deltaX >= Int(Int32.min), deltaX <= Int(Int32.max),
              deltaY >= Int(Int32.min), deltaY <= Int(Int32.max),
              let event = CGEvent(scrollWheelEvent2Source: nil, units: .pixel, wheelCount: 2,
                                  wheel1: Int32(deltaY), wheel2: Int32(deltaX), wheel3: 0) else {
            throw SurfaceControlError.invalidInput
        }
        event.location = location
        try post([(event, CGPoint(x: x, y: y))], to: native)
    }

    public func type(window: WindowInfo, text: String) throws {
        let native = try requireFocusedWindow(window)
        guard !text.isEmpty, text.count <= options.maxTextLength else {
            throw SurfaceControlError.invalidInput
        }
        guard let down = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: true),
              let up = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: false) else {
            throw SurfaceControlError.nativeFailure
        }
        let characters = Array(text.utf16)
        down.keyboardSetUnicodeString(stringLength: characters.count, unicodeString: characters)
        up.keyboardSetUnicodeString(stringLength: characters.count, unicodeString: characters)
        down.postToPid(pid_t(native.info.pid))
        up.postToPid(pid_t(native.info.pid))
    }

    public func press(window: WindowInfo, key: String, modifiers: Set<String> = []) throws {
        let native = try requireFocusedWindow(window)
        let keys: [String: CGKeyCode] = [
            "enter": 36, "tab": 48, "escape": 53, "space": 49,
            "left": 123, "right": 124, "down": 125, "up": 126,
            "backspace": 51, "delete": 117,
        ]
        guard let code = keys[key.lowercased()] else { throw SurfaceControlError.invalidInput }
        var flags: CGEventFlags = []
        for modifier in modifiers {
            switch modifier.lowercased() {
            case "command": flags.insert(.maskCommand)
            case "control": flags.insert(.maskControl)
            case "alt": flags.insert(.maskAlternate)
            case "shift": flags.insert(.maskShift)
            default: throw SurfaceControlError.invalidInput
            }
        }
        guard let down = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: nil, virtualKey: code, keyDown: false) else {
            throw SurfaceControlError.nativeFailure
        }
        down.flags = flags
        up.flags = flags
        down.postToPid(pid_t(native.info.pid))
        up.postToPid(pid_t(native.info.pid))
    }

    private func requireWindow(_ target: WindowInfo) throws -> NativeWindow {
        guard target.id.hasPrefix("window:"), target.pid > 0, !target.processStartID.isEmpty else {
            throw SurfaceControlError.invalidInput
        }
        guard let values = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID
        ) as? [[String: Any]] else {
            throw SurfaceControlError.nativeFailure
        }
        for value in values {
            guard let pidValue = value[kCGWindowOwnerPID as String] as? NSNumber,
                  let windowValue = value[kCGWindowNumber as String] as? NSNumber,
                  let boundsValue = value[kCGWindowBounds as String] as? [String: Any],
                  let rectangle = CGRect(dictionaryRepresentation: boundsValue as CFDictionary),
                  rectangle.width > 0, rectangle.height > 0 else { continue }
            let pid = pidValue.intValue
            guard pid == target.pid else { continue }
            let startID: String
            if let processStart {
                guard let observed = processStart(pid) else { continue }
                startID = observed
            } else {
                guard let application = NSRunningApplication(processIdentifier: pid_t(pid)),
                      let launched = application.launchDate else { continue }
                startID = "\(pid):\(String(format: "%.6f", launched.timeIntervalSince1970))"
            }
            let id = opaqueSurfaceID("window", String(pid), startID, String(windowValue.uint32Value))
            guard id == target.id else { continue }
            guard pid == target.pid, startID == target.processStartID else {
                throw SurfaceControlError.staleReference
            }
            let currentBounds = surfaceBounds(rectangle)
            guard currentBounds == target.bounds else { throw SurfaceControlError.staleReference }
            return NativeWindow(
                info: WindowInfo(id: id, pid: pid, processStartID: startID,
                                 bounds: currentBounds, onScreen: true),
                windowID: windowValue.uint32Value
            )
        }
        throw SurfaceControlError.staleReference
    }

    private func requireFocusedWindow(_ target: WindowInfo) throws -> NativeWindow {
        guard AXIsProcessTrusted() else { throw SurfaceControlError.permissionDenied }
        let native = try requireWindow(target)
        let root = AXUIElementCreateApplication(pid_t(native.info.pid))
        AXUIElementSetMessagingTimeout(root, 0.25)
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(root, kAXFocusedWindowAttribute as CFString, &value) == .success,
              let value, CFGetTypeID(value) == AXUIElementGetTypeID() else {
            throw SurfaceControlError.notFocused
        }
        let focused = unsafeBitCast(value, to: AXUIElement.self)
        var positionValue: CFTypeRef?
        var sizeValue: CFTypeRef?
        guard AXUIElementCopyAttributeValue(focused, kAXPositionAttribute as CFString, &positionValue) == .success,
              AXUIElementCopyAttributeValue(focused, kAXSizeAttribute as CFString, &sizeValue) == .success,
              let positionValue, let sizeValue,
              CFGetTypeID(positionValue) == AXValueGetTypeID(),
              CFGetTypeID(sizeValue) == AXValueGetTypeID() else {
            throw SurfaceControlError.notFocused
        }
        var position = CGPoint.zero
        var size = CGSize.zero
        guard AXValueGetValue(unsafeBitCast(positionValue, to: AXValue.self), .cgPoint, &position),
              AXValueGetValue(unsafeBitCast(sizeValue, to: AXValue.self), .cgSize, &size),
              abs(position.x - Double(native.info.bounds.x)) < 1,
              abs(position.y - Double(native.info.bounds.y)) < 1,
              abs(size.width - Double(native.info.bounds.width)) < 1,
              abs(size.height - Double(native.info.bounds.height)) < 1 else {
            throw SurfaceControlError.notFocused
        }
        return native
    }

    /// Requires the process to be the frontmost application. It asks the application's own
    /// Accessibility element: NSWorkspace's `frontmostApplication` stays stale in a process whose
    /// main run loop is not running, and the system-wide focused application can fail to answer.
    private func requireFrontmost(_ pid: Int) throws {
        let application = AXUIElementCreateApplication(pid_t(pid))
        AXUIElementSetMessagingTimeout(application, 0.25)
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(application, kAXFrontmostAttribute as CFString, &value) == .success,
              let frontmost = value as? Bool, frontmost else {
            throw SurfaceControlError.notFocused
        }
    }

    private func point(_ window: WindowInfo, x: Int, y: Int) throws -> CGPoint {
        guard x >= 0, y >= 0, x < window.bounds.width, y < window.bounds.height else {
            throw SurfaceControlError.invalidInput
        }
        return CGPoint(x: window.bounds.x + x, y: window.bounds.y + y)
    }
}
#endif
