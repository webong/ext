import Foundation
#if os(macOS)
import ApplicationServices
import CoreGraphics

public struct PointerDisplay: Codable, Equatable, Sendable {
    public let id: String
    public let x: Int
    public let y: Int
    public let width: Int
    public let height: Int
    public let coordinateSpace: String
    public init(id: String, x: Int, y: Int, width: Int, height: Int, coordinateSpace: String = "display-top-left-points") {
        self.id = id; self.x = x; self.y = y; self.width = width; self.height = height
        self.coordinateSpace = coordinateSpace
    }
}

public protocol DisplayPointerEvents: DesktopPointerEvents {
    func displays() throws -> [PointerDisplay]
    func inputAllowed() -> Bool
}

public struct SystemDisplayPointerEvents: DisplayPointerEvents {
    private let native = SystemDesktopPointerEvents()
    public init() {}
    public func displays() throws -> [PointerDisplay] {
        var ids = [CGDirectDisplayID](repeating: 0, count: 64)
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(64, &ids, &count) == .success, count > 0 else { throw DesktopPointerError.nativeFailure }
        return try ids.prefix(Int(count)).map { id in
            guard let uuid = CGDisplayCreateUUIDFromDisplayID(id)?.takeRetainedValue() else { throw DesktopPointerError.nativeFailure }
            let bounds = CGDisplayBounds(id)
            guard !bounds.isEmpty, !bounds.isInfinite, !bounds.isNull else { throw DesktopPointerError.nativeFailure }
            return PointerDisplay(id: CFUUIDCreateString(nil, uuid) as String,
                x: Int(bounds.minX), y: Int(bounds.minY), width: Int(bounds.width), height: Int(bounds.height))
        }
    }
    public func inputAllowed() -> Bool { AXIsProcessTrusted() }
    public func displayBounds() throws -> CGRect { try native.displayBounds() }
    public func post(_ event: DesktopPointerEvent) throws { try native.post(event) }
    public func buttonsPressed() -> Bool { native.buttonsPressed() }
    public func release(button: DesktopPointerButton, x: Int, y: Int) throws { try native.release(button: button, x: x, y: y) }
}

/// The caller selects a display and separately grants whole-display input.
/// Selected-window grants never authorize these sessions.
public struct SystemDisplayPointer: Sendable {
    private let events: DisplayPointerEvents
    public init(events: DisplayPointerEvents = SystemDisplayPointerEvents()) { self.events = events }
    public func displays() throws -> [PointerDisplay] { try events.displays() }
    public func openSession(display: PointerDisplay, maxDuration: TimeInterval) throws -> DisplayPointerSession {
        try Task.checkCancellation()
        guard events.inputAllowed() else { throw DesktopPointerError.permissionDenied }
        guard display.width > 0, display.height > 0, !display.id.isEmpty,
              display.coordinateSpace == "display-top-left-points" else { throw DesktopPointerError.invalidInput }
        let scoped = SelectedDisplayEvents(selected: display, native: events)
        _ = try scoped.displayBounds()
        let session = try SystemDesktopPointer(events: scoped).openSession(maxDuration: maxDuration)
        return DisplayPointerSession(display: display, session: session, validate: { _ = try scoped.displayBounds() })
    }
    /// Tie held input to an owning task, including cancellation while idle.
    public func withSession<T: Sendable>(display: PointerDisplay, maxDuration: TimeInterval,
        operation: @Sendable (DisplayPointerSession) async throws -> T) async throws -> T {
        let session = try openSession(display: display, maxDuration: maxDuration)
        return try await withTaskCancellationHandler {
            do {
                let result = try await operation(session)
                try session.close()
                return result
            } catch { try? session.close(); throw error }
        } onCancel: { try? session.close() }
    }
}

private struct SelectedDisplayEvents: DesktopPointerEvents {
    let selected: PointerDisplay
    let native: DisplayPointerEvents
    func displayBounds() throws -> CGRect {
        guard try native.displays().contains(selected) else { throw DesktopPointerError.staleDisplay }
        guard native.inputAllowed() else { throw DesktopPointerError.permissionDenied }
        return CGRect(x: selected.x, y: selected.y, width: selected.width, height: selected.height)
    }
    func post(_ event: DesktopPointerEvent) throws {
        // Cleanup must release only this session's buttons even if the selected
        // display was disconnected. Other events always recheck its geometry.
        if case .up = event {} else { _ = try displayBounds() }
        try native.post(event)
    }
    func buttonsPressed() -> Bool { native.buttonsPressed() }
    func release(button: DesktopPointerButton, x: Int, y: Int) throws { try native.release(button: button, x: x, y: y) }
}

public final class DisplayPointerSession: @unchecked Sendable {
    public let display: PointerDisplay
    private let session: SystemPointerSession
    private let lock = NSRecursiveLock()
    private var monitor: DispatchSourceTimer?
    fileprivate init(display: PointerDisplay, session: SystemPointerSession, validate: @escaping @Sendable () throws -> Void) {
        self.display = display; self.session = session
        let monitor = DispatchSource.makeTimerSource(queue: .global(qos: .userInitiated))
        monitor.schedule(deadline: .now() + .milliseconds(100), repeating: .milliseconds(100))
        monitor.setEventHandler { [weak self] in
            guard let self else { return }
            if self.isClosed { try? self.close(); return }
            do { try validate() } catch { try? self.close() }
        }
        monitor.resume()
        self.monitor = monitor
    }
    deinit { try? close() }
    public var isClosed: Bool { session.isClosed }
    public var cleanupError: Error? { session.cleanupError }
    public func move(to point: DesktopPoint) throws { try perform { try session.move(to: point) } }
    public func down(at point: DesktopPoint, button: DesktopPointerButton = .left) throws { try perform { try session.down(at: point, button: button) } }
    public func up(at point: DesktopPoint, button: DesktopPointerButton = .left) throws { try perform { try session.up(at: point, button: button) } }
    public func drag(from start: DesktopPoint, to end: DesktopPoint, button: DesktopPointerButton = .left) throws {
        try perform {
            guard start.x >= 0, start.y >= 0, start.x < display.width, start.y < display.height,
                  end.x >= 0, end.y >= 0, end.x < display.width, end.y < display.height else { throw DesktopPointerError.outsideDisplays }
            try session.down(at: start, button: button)
            try session.move(to: end)
            try session.up(at: end, button: button)
        }
    }
    public func scroll(at point: DesktopPoint, deltaX: Int = 0, deltaY: Int) throws {
        try perform { try session.scroll(at: point, deltaX: deltaX, deltaY: deltaY) }
    }
    public func close() throws {
        lock.lock(); defer { lock.unlock() }
        monitor?.cancel(); monitor = nil
        try session.close()
    }
    private func perform(_ operation: () throws -> Void) throws {
        lock.lock(); defer { lock.unlock() }
        do { try Task.checkCancellation(); try operation() }
        catch { try? close(); throw error }
    }
}
#endif
