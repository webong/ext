#if os(macOS)
import ApplicationServices
import Foundation

/// The process generation and optional window selected by the caller.
public struct AccessibilityScope: Equatable, Sendable {
    public let pid: Int
    public let processStartID: String
    public let window: WindowInfo?

    public init(pid: Int, processStartID: String, window: WindowInfo? = nil) {
        self.pid = pid
        self.processStartID = processStartID
        self.window = window
    }

    /// Captures the generation of a caller-selected PID, including for apps without windows.
    public static func application(pid: Int) throws -> Self {
        guard let native = pid_t(exactly: pid), native > 0 else { throw AccessibilityControlError.invalidInput }
        guard let processStartID = macOSProcessStartID(native) else { throw AccessibilityControlError.staleReference }
        return Self(pid: pid, processStartID: processStartID)
    }
}

/// A reference to a live element held by one observation.
public struct AccessibilityElementHandle: Hashable, Sendable {
    fileprivate let observationID: UUID
    fileprivate let index: Int
}

public struct ScopedAccessibilityElement: Equatable, Sendable {
    public let handle: AccessibilityElementHandle
    public let parent: AccessibilityElementHandle?
    public let attributes: [String: AccessibilityAttributeValue]
    public let actions: [String]
    public let writableAttributes: [String]
}

/// A bounded observation that retains the native elements for its lifetime. The caller owns
/// target selection, grants and permission prompting.
@MainActor
public final class ScopedAccessibilityObservation {
    public let scope: AccessibilityScope
    public let status: SurfaceCollectionStatus
    public let elements: [ScopedAccessibilityElement]

    private struct Node {
        let element: AXUIElement
        let parent: AccessibilityElementHandle?
        let depth: Int
    }

    private let id: UUID
    private let target: ScopedAXTarget
    private let options: AccessibilityOptions
    private let nativeElements: [AXUIElement]

    private init(id: UUID, target: ScopedAXTarget, options: AccessibilityOptions, status: SurfaceCollectionStatus,
                 elements: [ScopedAccessibilityElement], nativeElements: [AXUIElement]) {
        self.id = id
        self.target = target
        self.scope = target.scope
        self.options = options
        self.status = status
        self.elements = elements
        self.nativeElements = nativeElements
    }

    static func observe(scope: AccessibilityScope, options: AccessibilityOptions) throws -> ScopedAccessibilityObservation {
        let target = try ScopedAXTarget(scope: scope)
        let ax = ScopedAX(bound: ObservationBound(timeout: options.timeout))
        try AccessibilityObservationError.check(ax.bound)
        try target.requireGeneration()
        guard AXIsProcessTrusted() else { throw AccessibilityControlError.permissionDenied }
        let root = try target.root(using: ax)
        let id = UUID()
        let observedAt = surfaceTimestamp(Date())
        var queue = [Node(element: root, parent: nil, depth: 0)]
        var seen = Set([root])
        var elements: [ScopedAccessibilityElement] = []
        var nativeElements: [AXUIElement] = []
        var partial = false
        var textBytesRemaining = 1_048_576
        var cursor = 0
        while cursor < queue.count {
            let node = queue[cursor]
            cursor += 1
            let handle = AccessibilityElementHandle(observationID: id, index: elements.count)
            do {
                try target.requirePID(node.element, using: ax)
                try target.requireWindow(node.element, rootedAt: root, using: ax)
                let description = try describe(node, handle: handle, options: options, using: ax,
                                               textBytesRemaining: &textBytesRemaining, partial: &partial)
                elements.append(description)
                nativeElements.append(node.element)
            } catch let error as AccessibilityControlError where node.parent != nil && observationCanContinue(error) {
                partial = true
                continue
            }

            let remaining = node.depth < options.maxDepth ? options.maxElements - queue.count : 0
            do {
                let children = try ax.children(of: node.element, limit: remaining)
                if children.limited { partial = true }
                for child in children.elements where seen.insert(child).inserted {
                    queue.append(Node(element: child, parent: handle, depth: node.depth + 1))
                }
            } catch let error as AccessibilityControlError where observationCanContinue(error) {
                partial = true
            }
        }
        try AccessibilityObservationError.check(ax.bound)
        try target.requireGeneration()
        if scope.window != nil, !CFEqual(root, try target.root(using: ax)) {
            throw AccessibilityControlError.staleReference
        }
        try AccessibilityObservationError.check(ax.bound)
        let status = SurfaceCollectionStatus(state: partial ? "partial" : "complete",
            detail: partial ? "accessibility limits reached or native data unavailable" : nil, observedAt: observedAt)
        return ScopedAccessibilityObservation(id: id, target: target, options: options, status: status,
                                              elements: elements, nativeElements: nativeElements)
    }

    /// Reads a plain-data attribute from the observed element. Absent attributes return nil.
    public func read(element: AccessibilityElementHandle, attribute: String) throws -> AccessibilityAttributeValue? {
        try read(element: element, attribute: attribute, timeout: options.timeout)
    }

    /// Reads an attribute within the caller's bound for this operation.
    public func read(element: AccessibilityElementHandle, attribute: String, timeout: TimeInterval) throws
        -> AccessibilityAttributeValue? {
        guard Self.validName(attribute) else { throw AccessibilityControlError.invalidInput }
        let ax = try control(timeout: timeout)
        let native = try resolve(element, using: ax)
        let value = try ax.attribute(attribute, of: native)
        try AccessibilityObservationError.check(ax.bound)
        try target.requireGeneration()
        return try value.map(decodeAccessibilityAttribute)
    }

    /// Writes an attribute reported writable by the observation and still writable on the element.
    public func set(element: AccessibilityElementHandle, attribute: String, value: AccessibilityAttributeValue) throws {
        try set(element: element, attribute: attribute, value: value, timeout: options.timeout)
    }

    /// Writes an attribute within the caller's bound for this operation.
    public func set(element: AccessibilityElementHandle, attribute: String, value: AccessibilityAttributeValue,
                    timeout: TimeInterval) throws {
        guard Self.validName(attribute) else { throw AccessibilityControlError.invalidInput }
        let ax = try control(timeout: timeout)
        let encoded = try encodeAccessibilityAttribute(value)
        let native = try resolve(element, using: ax)
        guard elements[element.index].writableAttributes.contains(attribute), try ax.isSettable(attribute, on: native) else {
            throw AccessibilityControlError.unsupported
        }
        try target.requireGeneration()
        try ax.requireSuccess(try ax.call(native) { AXUIElementSetAttributeValue(native, attribute as CFString, encoded) })
    }

    /// Performs an action reported by the observation and still supported on the element.
    public func perform(element: AccessibilityElementHandle, action: String) throws {
        try perform(element: element, action: action, timeout: options.timeout)
    }

    /// Performs an action within the caller's bound for this operation.
    public func perform(element: AccessibilityElementHandle, action: String, timeout: TimeInterval) throws {
        guard Self.validName(action) else { throw AccessibilityControlError.invalidInput }
        let ax = try control(timeout: timeout)
        let native = try resolve(element, using: ax)
        guard elements[element.index].actions.contains(action), try ax.names(of: native, actions: true).contains(action) else {
            throw AccessibilityControlError.unsupported
        }
        try target.requireGeneration()
        try ax.requireSuccess(try ax.call(native) { AXUIElementPerformAction(native, action as CFString) })
    }

    private func control(timeout: TimeInterval) throws -> ScopedAX {
        guard ObservationBound.valid(timeout) else { throw AccessibilityObservationError.invalidLimit }
        return ScopedAX(bound: ObservationBound(timeout: timeout))
    }

    private func resolve(_ handle: AccessibilityElementHandle, using ax: ScopedAX) throws -> AXUIElement {
        guard handle.observationID == id, elements.indices.contains(handle.index) else {
            throw AccessibilityControlError.outOfScope
        }
        try target.requireGeneration()
        guard AXIsProcessTrusted() else { throw AccessibilityControlError.permissionDenied }
        let currentRoot = try target.root(using: ax)
        guard CFEqual(currentRoot, nativeElements[0]) else { throw AccessibilityControlError.staleReference }

        // Verify each originally observed edge against the live tree. A matching role, frame,
        // identifier or child index gives no authority to replace the retained native reference.
        var index = handle.index
        while let parent = elements[index].parent {
            let child = nativeElements[index]
            let children = try ax.children(of: nativeElements[parent.index], limit: options.maxElements)
            guard children.elements.contains(where: { CFEqual($0, child) }) else {
                throw children.limited ? AccessibilityControlError.outOfScope : AccessibilityControlError.staleReference
            }
            index = parent.index
        }
        let native = nativeElements[handle.index]
        try target.requirePID(native, using: ax)
        try target.requireWindow(native, rootedAt: nativeElements[0], using: ax)
        try target.requireGeneration()
        return native
    }

    private static func validName(_ name: String) -> Bool {
        name.hasPrefix("AX") && name.utf8.count <= 128 && !name.contains(where: { $0.isNewline || $0 == "\0" })
    }

    private static func observationCanContinue(_ error: AccessibilityControlError) -> Bool {
        error == .nativeFailure || error == .staleReference || error == .outOfScope || error == .unsupported
    }

    private static let metadataAttributes = [kAXRoleAttribute, kAXSubroleAttribute, kAXIdentifierAttribute,
        kAXEnabledAttribute, kAXFocusedAttribute, kAXSelectedAttribute, kAXPositionAttribute, kAXSizeAttribute,
        kAXSelectedTextRangeAttribute]

    private static let textAttributes = [kAXTitleAttribute, kAXValueAttribute, kAXDescriptionAttribute,
        kAXHelpAttribute, kAXPlaceholderValueAttribute, kAXSelectedTextAttribute]

    private static func describe(_ node: Node, handle: AccessibilityElementHandle, options: AccessibilityOptions,
                                 using ax: ScopedAX, textBytesRemaining: inout Int, partial: inout Bool) throws
        -> ScopedAccessibilityElement {
        let available = try ax.names(of: node.element, actions: false)
        let selected = options.includeText ? metadataAttributes + textAttributes : metadataAttributes
        var attributes: [String: AccessibilityAttributeValue] = [:]
        for name in selected where available.contains(name) {
            guard let native = try ax.attribute(name, of: node.element) else { continue }
            let value: AccessibilityAttributeValue
            do {
                value = try decodeAccessibilityAttribute(native)
            } catch AccessibilityControlError.unsupported {
                if CFGetTypeID(native) == CFStringGetTypeID() { partial = true }
                continue
            }
            if case .string(let text) = value {
                guard text.utf8.count <= textBytesRemaining else { partial = true; continue }
                textBytesRemaining -= text.utf8.count
            }
            attributes[name] = value
        }
        var writable: [String] = []
        for name in available.prefix(256) where validName(name) {
            do {
                if try ax.isSettable(name, on: node.element) { writable.append(name) }
            } catch AccessibilityControlError.nativeFailure {
                // AppKit can advertise an attribute whose writability query fails.
                partial = true
            }
        }
        let actions: [String]
        do {
            actions = try ax.names(of: node.element, actions: true)
        } catch AccessibilityControlError.nativeFailure {
            partial = true
            actions = []
        }
        if available.count > 256 || actions.count > 256 { partial = true }
        return ScopedAccessibilityElement(handle: handle, parent: node.parent, attributes: attributes,
            actions: actions.prefix(256).filter(validName).sorted(), writableAttributes: writable.sorted())
    }
}
#endif
