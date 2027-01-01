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

/// Declares whether `SystemSurfaceController` runs on the user's own macOS desktop (the default)
/// or inside an isolated desktop/VM session that its provider owns (`docs/adr-agent-desktop.md`).
/// The provider must opt into `.isolatedDesktop` explicitly; the controller never guesses.
public enum SurfaceControlScope: String, Equatable, Sendable {
    case userDesktop = "user-desktop"
    case isolatedDesktop = "isolated-desktop"
}
/// Local capture and window-addressed pointer input primitives for observed macOS
/// windows. It owns no allowlist, approval UI, remote protocol, or long-lived
/// input session. Every call revalidates the opaque surface and process start.
@MainActor
public final class SystemSurfaceController {
    /// The input kinds `SystemSurfaceController` supports on the user's own macOS desktop.
    /// Standalone pointer moves and keyboard events are refused (`unsupported`) because AppKit
    /// cannot guarantee they stay on the approved window.
    public static let userDesktopInputKinds: [SurfaceInputKind] = [
        .pointerClick, .pointerDrag, .pointerScroll,
    ]

    /// Builds the `ext.system.surface.session/v1` feature profile for `SystemSurfaceController`
    /// on the user's own macOS desktop, where `keyboard` is always `unsupported`.
    public static func userDesktopFeatures(
        capture: SurfaceSessionFeatureStatus,
        pointer: SurfaceSessionFeatureStatus,
        accessibility: SurfaceSessionFeatureStatus
    ) -> SurfaceSessionFeatures {
        SurfaceSessionFeatures(
            capture: capture,
            pointer: pointer,
            keyboard: .unsupported,
            accessibility: accessibility,
            inputKinds: pointer == .unsupported ? nil : userDesktopInputKinds
        )
    }

    /// Checks whether `kind` is supported on the user's own macOS desktop, throwing
    /// `SurfaceControlError.unsupported` for `pointer-move`, `keyboard-text`, and `keyboard-key`.
    public static func requireUserDesktopSupport(for kind: SurfaceInputKind) throws {
        guard userDesktopInputKinds.contains(kind) else {
            throw SurfaceControlError.unsupported
        }
    }

    private struct NativeWindow {
        let info: WindowInfo
        let windowID: CGWindowID
    }

    private let options: SurfaceControlOptions
    private let scope: SurfaceControlScope
    private let beforeDelivery: (() throws -> Void)?
    private let processStart: ((Int) -> String?)?

    /// `beforeDelivery` can enforce a caller deadline immediately before input submission.
    public init(options: SurfaceControlOptions = try! SurfaceControlOptions(),
                scope: SurfaceControlScope = .userDesktop,
                beforeDelivery: (() throws -> Void)? = nil,
                processStart: ((Int) -> String?)? = nil) {
        self.options = options
        self.scope = scope
        self.beforeDelivery = beforeDelivery
        self.processStart = processStart
    }

    /// The scope this controller was explicitly configured with.
    public var controlScope: SurfaceControlScope { scope }

    /// The portable input kinds available under this controller's scope.
    public var supportedInputKinds: [String] {
        switch scope {
        case .userDesktop:
            return ["pointer-click", "pointer-drag", "pointer-scroll"]
        case .isolatedDesktop:
            return ["pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key"]
        }
    }

    /// Whether keyboard input is supported under this controller's scope.
    public var keyboardSupported: Bool { scope == .isolatedDesktop }

    /// Lists up to `limit` on-screen windows owned by the specified running process.
    public func windows(pid: Int, limit: Int = 256) throws -> [WindowInfo] {
        guard let nativePID = pid_t(exactly: pid), nativePID > 0 else { throw SurfaceControlError.invalidInput }
        guard (1...65_536).contains(limit) else { throw SurfaceControlError.invalidLimit }
        guard let startID = generation(nativePID) else { throw SurfaceControlError.staleReference }
        let windows = try windowRecords().lazy.compactMap { self.window($0, pid: nativePID, startID: startID) }
        let result = Array(windows.prefix(limit).map(\.info))
        guard generation(nativePID) == startID else { throw SurfaceControlError.staleReference }
        return result
    }

    /// What the listed windows call themselves, by `WindowInfo.id`, as one-line titles for a person to
    /// read. macOS gives another app's titles only to a process with the Screen Recording grant. A
    /// window without one, or that closed, is left out.
    public func titles(of windows: [WindowInfo]) throws -> [String: String] {
        let wanted = Dictionary(windows.map { ($0.id, $0) }, uniquingKeysWith: { first, _ in first })
        var titles: [String: String] = [:]
        for (pid, startID) in Dictionary(windows.map { ($0.pid, $0.processStartID) }, uniquingKeysWith: { first, _ in first }) {
            guard let pid = pid_t(exactly: pid), pid > 0, !startID.isEmpty else { throw SurfaceControlError.invalidInput }
            let records = try windowRecords()
            guard generation(pid) == startID else { continue }
            for record in records {
                guard let id = window(record, pid: pid, startID: startID)?.info.id, wanted[id] != nil,
                      let text = record[kCGWindowName as String] as? String else { continue }
                titles[id] = SurfaceSessionWire.title(text)
            }
        }
        return titles
    }

    /// Refreshes the geometry of the same window and process generation. Capture and input
    /// require matching geometry, so callers can keep the original `WindowInfo` for those calls.
    public func currentWindow(_ target: WindowInfo) throws -> WindowInfo {
        try resolveWindow(target).info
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
        guard let captureWindow = content.windows.first(where: { $0.windowID == native.windowID }),
              captureWindow.owningApplication?.processID == pid_t(native.info.pid),
              surfaceBounds(captureWindow.frame) == native.info.bounds else {
            throw SurfaceControlError.staleReference
        }
        _ = try requireWindow(window)
        let filter = SCContentFilter(desktopIndependentWindow: captureWindow)
        let scale = Double(filter.pointPixelScale)
        let pixelWidth = ceil(filter.contentRect.width * scale)
        let pixelHeight = ceil(filter.contentRect.height * scale)
        guard pixelWidth.isFinite, pixelHeight.isFinite, pixelWidth > 0, pixelHeight > 0 else {
            throw SurfaceControlError.nativeFailure
        }
        guard pixelWidth * pixelHeight <= Double(options.maxPixels) else { throw SurfaceControlError.captureTooLarge }
        let width = Int(pixelWidth)
        let height = Int(pixelHeight)
        let configuration = SCStreamConfiguration()
        configuration.width = width
        configuration.height = height
        configuration.captureResolution = .best
        configuration.ignoreShadowsSingleWindow = true
        let image = try await SurfaceControlError.race(bound) {
            try await SCScreenshotManager.captureImage(contentFilter: filter, configuration: configuration)
        }
        try SurfaceControlError.check(bound)
        _ = try requireWindow(window)
        guard image.width > 0, image.height > 0, image.width <= options.maxPixels / image.height else {
            throw SurfaceControlError.captureTooLarge
        }
        let bitmap = NSBitmapImageRep(cgImage: image)
        guard let data = bitmap.representation(using: .png, properties: [:]) else {
            throw SurfaceControlError.nativeFailure
        }
        try SurfaceControlError.check(bound)
        guard data.count <= options.maxBytes else { throw SurfaceControlError.captureTooLarge }
        return SurfaceCapture(format: "image/png", width: image.width, height: image.height, data: data)
    }

    /// Moves the pointer to a window-local point. On `.userDesktop` this returns `unsupported`
    /// because AppKit can forward one posted move to multiple windows; on `.isolatedDesktop`
    /// (explicitly configured by an isolated desktop or VM provider) it posts to
    /// `kCGSessionEventTap`, never `kCGHIDEventTap`.
    public func move(window: WindowInfo, x: Int, y: Int) throws {
        let native = try requireFocusedWindow(window)
        let location = try point(native.info, x: x, y: y)
        guard scope == .isolatedDesktop else {
            throw SurfaceControlError.unsupported
        }
        guard CGPreflightPostEventAccess() else { throw SurfaceControlError.permissionDenied }
        if let beforeDelivery { try beforeDelivery() }
        guard let event = CGEvent(mouseEventSource: nil, mouseType: .mouseMoved,
                                  mouseCursorPosition: location, mouseButton: .left) else {
            throw SurfaceControlError.nativeFailure
        }
        event.post(tap: .cgSessionEventTap)
    }

    /// Clicks the selected window at a window-local point. The window must be the focused window
    /// of the frontmost application, so the click is never spent activating it; otherwise it
    /// throws `notFocused`. Each event names the window and its window-local point, which AppKit
    /// needs to route an event posted to a process to that window; when the event cannot carry
    /// them it throws `unsupported`.
    public func click(window: WindowInfo, x: Int, y: Int, button: SurfacePointerButton = .left) throws {
        let native = try requireFocusedWindow(window)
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
        try post([(down, local), (up, local)], to: native, frontmost: true)
    }

    /// Addresses each event to the window at its window-local point and posts them to the
    /// window's process. It builds them all before posting any, so a refusal sends nothing.
    private func post(_ events: [(CGEvent, CGPoint)], to native: NativeWindow, frontmost: Bool = false) throws {
        let windowed = try events.map { try Self.windowed($0.0, window: native.windowID, local: $0.1) }
        guard CGPreflightPostEventAccess() else { throw SurfaceControlError.permissionDenied }
        if frontmost { try requireFrontmost(native.info.pid) }
        _ = try requireFocusedWindow(native.info)
        _ = try requireWindow(native.info)
        try beforeDelivery?()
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
        try post([(down, first), (dragged, last), (up, last)], to: native, frontmost: true)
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

    /// Types text into the selected window. On `.userDesktop` this returns `unsupported`; on
    /// `.isolatedDesktop` it posts Unicode key events through `kCGSessionEventTap` (never HID).
    public func type(window: WindowInfo, text: String) throws {
        _ = try requireFocusedWindow(window)
        guard !text.isEmpty, text.count <= options.maxTextLength else {
            throw SurfaceControlError.invalidInput
        }
        guard scope == .isolatedDesktop else {
            try refuseUnaddressableKeyboardInput()
        }
        guard CGPreflightPostEventAccess() else { throw SurfaceControlError.permissionDenied }
        if let beforeDelivery { try beforeDelivery() }
        for scalar in text.unicodeScalars {
            let units = Array(String(scalar).utf16)
            guard let down = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: true),
                  let up = CGEvent(keyboardEventSource: nil, virtualKey: 0, keyDown: false) else {
                throw SurfaceControlError.nativeFailure
            }
            units.withUnsafeBufferPointer { buf in
                guard let base = buf.baseAddress else { return }
                down.keyboardSetUnicodeString(stringLength: buf.count, unicodeString: base)
                up.keyboardSetUnicodeString(stringLength: buf.count, unicodeString: base)
            }
            down.post(tap: .cgSessionEventTap)
            up.post(tap: .cgSessionEventTap)
        }
    }

    /// Presses one named key with optional modifiers. On `.userDesktop` this returns
    /// `unsupported`; on `.isolatedDesktop` it posts through `kCGSessionEventTap` (never HID).
    public func press(window: WindowInfo, key: String, modifiers: Set<String> = []) throws {
        _ = try requireFocusedWindow(window)
        guard let virtualKey = Self.virtualKeyCode(for: key),
              let flags = Self.modifierFlags(for: modifiers) else {
            throw SurfaceControlError.invalidInput
        }
        guard scope == .isolatedDesktop else {
            try refuseUnaddressableKeyboardInput()
        }
        guard CGPreflightPostEventAccess() else { throw SurfaceControlError.permissionDenied }
        if let beforeDelivery { try beforeDelivery() }
        guard let down = CGEvent(keyboardEventSource: nil, virtualKey: virtualKey, keyDown: true),
              let up = CGEvent(keyboardEventSource: nil, virtualKey: virtualKey, keyDown: false) else {
            throw SurfaceControlError.nativeFailure
        }
        down.flags = flags
        up.flags = flags
        down.post(tap: .cgSessionEventTap)
        up.post(tap: .cgSessionEventTap)
    }

    /// Maps portable `ext.system.surface` key names to macOS hardware-independent virtual keycodes.
    static func virtualKeyCode(for key: String) -> CGKeyCode? {
        switch key.lowercased() {
        case "enter": return 36
        case "tab": return 48
        case "space": return 49
        case "backspace": return 51
        case "escape": return 53
        case "delete": return 117
        case "left": return 123
        case "right": return 124
        case "down": return 125
        case "up": return 126
        default: return nil
        }
    }

    /// Maps portable modifier names to `CGEventFlags`.
    static func modifierFlags(for modifiers: Set<String>) -> CGEventFlags? {
        var flags: CGEventFlags = []
        for modifier in modifiers {
            switch modifier.lowercased() {
            case "command": flags.insert(.maskCommand)
            case "control": flags.insert(.maskControl)
            case "alt": flags.insert(.maskAlternate)
            case "shift": flags.insert(.maskShift)
            default: return nil
            }
        }
        return flags
    }

    private func refuseUnaddressableKeyboardInput() throws -> Never {
        guard CGPreflightPostEventAccess() else { throw SurfaceControlError.permissionDenied }
        // AppKit sends key events to the current responder even when they carry a window number.
        throw SurfaceControlError.unsupported
    }

    private func generation(_ pid: pid_t) -> String? {
        if let processStart { return processStart(Int(pid)) }
        return macOSProcessStartID(pid)
    }

    private func windowRecords() throws -> [[String: Any]] {
        guard let values = CGWindowListCopyWindowInfo(
            [.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID
        ) as? [[String: Any]] else {
            throw SurfaceControlError.nativeFailure
        }
        return values
    }

    private func window(_ value: [String: Any], pid: pid_t, startID: String) -> NativeWindow? {
        guard (value[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == pid,
              let number = (value[kCGWindowNumber as String] as? NSNumber)?.uint32Value,
              number != kCGNullWindowID,
              let bounds = value[kCGWindowBounds as String] as? [String: Any],
              let rectangle = CGRect(dictionaryRepresentation: bounds as CFDictionary),
              rectangle.width >= 1, rectangle.height >= 1 else { return nil }
        let id = opaqueSurfaceID("window", String(pid), startID, String(number))
        let info = WindowInfo(id: id, pid: Int(pid), processStartID: startID, bounds: surfaceBounds(rectangle), onScreen: true)
        return NativeWindow(info: info, windowID: number)
    }

    private func resolveWindow(_ target: WindowInfo) throws -> NativeWindow {
        guard target.id.hasPrefix("window:"), let pid = pid_t(exactly: target.pid), pid > 0,
              !target.processStartID.isEmpty else { throw SurfaceControlError.invalidInput }
        let startID = target.processStartID
        guard generation(pid) == startID,
              let current = try windowRecords().lazy.compactMap({ self.window($0, pid: pid, startID: startID) })
                  .first(where: { $0.info.id == target.id }),
              generation(pid) == startID else {
            throw SurfaceControlError.staleReference
        }
        return current
    }

    private func requireWindow(_ target: WindowInfo) throws -> NativeWindow {
        let current = try resolveWindow(target)
        guard current.info.bounds == target.bounds else { throw SurfaceControlError.staleReference }
        return current
    }

    private func requireFocusedWindow(_ target: WindowInfo) throws -> NativeWindow {
        guard AXIsProcessTrusted() else { throw SurfaceControlError.permissionDenied }
        let native = try requireWindow(target)
        guard let lookup = ScopedAXTarget.windowLookup else { throw SurfaceControlError.unsupported }
        let pid = pid_t(native.info.pid)
        let root = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(root, 0.25)
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(root, kAXFocusedWindowAttribute as CFString, &value) == .success,
              let value, CFGetTypeID(value) == AXUIElementGetTypeID() else {
            throw SurfaceControlError.notFocused
        }
        let focused = unsafeBitCast(value, to: AXUIElement.self)
        AXUIElementSetMessagingTimeout(focused, 0.25)
        var owner: pid_t = 0
        guard AXUIElementGetPid(focused, &owner) == .success, owner == pid else { throw SurfaceControlError.notFocused }
        var number = kCGNullWindowID
        let result = lookup(focused, &number)
        if result == .apiDisabled { throw SurfaceControlError.permissionDenied }
        guard result == .success, number != kCGNullWindowID else { throw SurfaceControlError.unsupported }
        guard number == native.windowID else { throw SurfaceControlError.notFocused }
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
