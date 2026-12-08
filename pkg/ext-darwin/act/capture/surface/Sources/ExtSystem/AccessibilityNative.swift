#if os(macOS)
import AppKit
import ApplicationServices

struct ScopedAX {
    let bound: ObservationBound

    func call(_ element: AXUIElement, _ body: () -> AXError) throws -> AXError {
        try AccessibilityObservationError.check(bound)
        let timeout = Float(min(bound.remaining, 0.25))
        guard timeout > 0 else { throw AccessibilityObservationError.timeout }
        try requireSuccess(AXUIElementSetMessagingTimeout(element, timeout))
        return body()
    }

    func requireSuccess(_ result: AXError) throws {
        switch result {
        case .success: return
        case .invalidUIElement: throw AccessibilityControlError.staleReference
        case .apiDisabled: throw AccessibilityControlError.permissionDenied
        case .attributeUnsupported, .actionUnsupported, .notImplemented, .noValue:
            throw AccessibilityControlError.unsupported
        default:
            try AccessibilityObservationError.check(bound)
            throw AccessibilityControlError.nativeFailure
        }
    }

    func attribute(_ name: String, of element: AXUIElement) throws -> CFTypeRef? {
        var value: CFTypeRef?
        let result = try call(element) { AXUIElementCopyAttributeValue(element, name as CFString, &value) }
        if result == .noValue || result == .attributeUnsupported { return nil }
        try requireSuccess(result)
        return value
    }

    func names(of element: AXUIElement, actions: Bool) throws -> [String] {
        var names: CFArray?
        let result = try call(element) {
            if actions { return AXUIElementCopyActionNames(element, &names) }
            return AXUIElementCopyAttributeNames(element, &names)
        }
        if result == .noValue || result == .actionUnsupported { return [] }
        try requireSuccess(result)
        guard let names = names as? [String] else { throw AccessibilityControlError.nativeFailure }
        return names
    }

    func isSettable(_ name: String, on element: AXUIElement) throws -> Bool {
        var settable = DarwinBoolean(false)
        let result = try call(element) { AXUIElementIsAttributeSettable(element, name as CFString, &settable) }
        if result == .attributeUnsupported || result == .noValue { return false }
        try requireSuccess(result)
        return settable.boolValue
    }

    /// Copy at most the number of children the caller can inspect.
    func children(of element: AXUIElement, attribute: String = kAXChildrenAttribute, limit: Int) throws
        -> (elements: [AXUIElement], limited: Bool) {
        var count = 0
        let result = try call(element) { AXUIElementGetAttributeValueCount(element, attribute as CFString, &count) }
        if result == .noValue || result == .attributeUnsupported { return ([], false) }
        try requireSuccess(result)
        guard count > 0, limit > 0 else { return ([], count > 0) }
        var values: CFArray?
        try requireSuccess(try call(element) {
            AXUIElementCopyAttributeValues(element, attribute as CFString, 0, min(limit, count), &values)
        })
        guard let values = values as? [AXUIElement] else { throw AccessibilityControlError.nativeFailure }
        return (values, values.count != count)
    }
}

func macOSProcessStartID(_ pid: pid_t) -> String? {
    guard let application = NSRunningApplication(processIdentifier: pid),
          !application.isTerminated, let launched = application.launchDate else { return nil }
    return "\(pid):\(String(format: "%.6f", launched.timeIntervalSince1970))"
}

@MainActor
struct ScopedAXTarget {
    private typealias WindowLookup = @convention(c) (AXUIElement, UnsafeMutablePointer<CGWindowID>) -> AXError

    // The AX API has no public AXUIElement-to-CGWindowID conversion. Resolve the native bridge
    // at runtime so app scope remains usable on systems without it.
    private static let windowLookup: WindowLookup? = {
        guard let process = dlopen(nil, RTLD_LAZY) else { return nil }
        defer { dlclose(process) }
        return dlsym(process, "_AXUIElementGetWindow").map { unsafeBitCast($0, to: WindowLookup.self) }
    }()

    let scope: AccessibilityScope
    let pid: pid_t

    init(scope: AccessibilityScope) throws {
        guard let pid = pid_t(exactly: scope.pid), pid > 0, !scope.processStartID.isEmpty else {
            throw AccessibilityControlError.invalidInput
        }
        if let window = scope.window {
            guard window.pid == scope.pid, window.processStartID == scope.processStartID,
                  window.id.hasPrefix("window:") else { throw AccessibilityControlError.invalidInput }
        }
        self.scope = scope
        self.pid = pid
    }

    func requireGeneration() throws {
        guard macOSProcessStartID(pid) == scope.processStartID else { throw AccessibilityControlError.staleReference }
    }

    func requirePID(_ element: AXUIElement, using ax: ScopedAX) throws {
        var owner: pid_t = 0
        try ax.requireSuccess(AXUIElementGetPid(element, &owner))
        guard owner == pid else { throw AccessibilityControlError.outOfScope }
    }

    func requireWindow(_ element: AXUIElement, rootedAt root: AXUIElement, using ax: ScopedAX) throws {
        guard scope.window != nil, !CFEqual(element, root),
              let window = try ax.attribute(kAXWindowAttribute, of: element) else { return }
        guard CFGetTypeID(window) == AXUIElementGetTypeID(), CFEqual(window, root) else {
            throw AccessibilityControlError.outOfScope
        }
    }

    func root(using ax: ScopedAX) throws -> AXUIElement {
        try requireGeneration()
        let app = AXUIElementCreateApplication(pid)
        guard let window = scope.window else { return app }
        guard let lookup = Self.windowLookup else { throw AccessibilityControlError.unsupported }
        let windows = try ax.children(of: app, attribute: kAXWindowsAttribute, limit: 65_536)
        var lookupFailed = false
        for candidate in windows.elements {
            do {
                try requirePID(candidate, using: ax)
                var number = kCGNullWindowID
                let result = try ax.call(candidate) { lookup(candidate, &number) }
                if result != .success {
                    if result == .apiDisabled { try ax.requireSuccess(result) }
                    lookupFailed = true
                    continue
                }
                if number != kCGNullWindowID, windowID(number) == window.id {
                    try requireGeneration()
                    return candidate
                }
            } catch AccessibilityControlError.staleReference {
                lookupFailed = true
            } catch AccessibilityControlError.outOfScope {
                // Some apps expose windows belonging to another process.
            }
        }
        try requireGeneration()
        if windows.limited || lookupFailed {
            // An unrelated AX lookup failure must not mask closure of the selected window.
            try AccessibilityObservationError.check(ax.bound)
            guard let current = CGWindowListCopyWindowInfo(.optionAll, kCGNullWindowID) as? [[String: Any]] else {
                throw AccessibilityControlError.nativeFailure
            }
            let exists = current.contains { entry in
                guard (entry[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == pid,
                      let number = entry[kCGWindowNumber as String] as? NSNumber else { return false }
                return windowID(number.uint32Value) == window.id
            }
            if exists { throw AccessibilityControlError.nativeFailure }
        }
        throw AccessibilityControlError.staleReference
    }

    private func windowID(_ number: CGWindowID) -> String {
        opaqueSurfaceID("window", String(pid), scope.processStartID, String(number))
    }
}
#endif
