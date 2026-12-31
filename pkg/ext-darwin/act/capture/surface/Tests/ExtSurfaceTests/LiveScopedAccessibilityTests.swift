#if os(macOS)
import AppKit
import ApplicationServices
import XCTest
@testable import ExtSurface

/// Run in a logged-in session with Accessibility using scripts/surface-click-darwin.sh --accessibility.
@MainActor
final class LiveScopedAccessibilityTests: XCTestCase {
    private struct State: Decodable {
        struct Window: Decodable {
            let number: Int
            let key: Bool
            let counts: [String: Int]
            let buttonGeneration: Int
        }

        let pid: Int
        let active: Bool
        let windows: [String: Window]
    }

    func testSelectedWindowRetainsScopeAndRejectsStaleElements() async throws {
        let env = ProcessInfo.processInfo.environment
        guard let path = env["EXT_SURFACE_LIVE_STATE"], let focusPath = env["EXT_SURFACE_LIVE_FOCUS_STATE"] else {
            throw XCTSkip("run scripts/surface-click-darwin.sh --accessibility")
        }
        guard AXIsProcessTrusted() else {
            XCTFail("the live test runner requires macOS Accessibility permission")
            return
        }

        let primary = try await wait(path, "fixture launch") { $0.windows.count == 2 }
        let secondary = try await wait(focusPath, "focus fixture launch") { $0.windows.count == 2 }
        XCTAssertNotEqual(primary.pid, secondary.pid)
        try activate(primary.pid)
        command("focus", window: "B", path: path)
        _ = try await wait(path, "B becomes the key window") {
            $0.active && $0.windows["B"]?.key == true && frontmost($0.pid)
        }

        let aWindow = try window("A", in: primary)
        let bWindow = try window("B", in: primary)
        XCTAssertEqual(aWindow.bounds, bWindow.bounds)
        XCTAssertNotEqual(aWindow.id, bWindow.id)
        let controller = SystemSurfaceController()
        let discovered = try controller.windows(pid: primary.pid)
        XCTAssertTrue(discovered.contains(aWindow))
        XCTAssertTrue(discovered.contains(bWindow))
        XCTAssertEqual(try controller.currentWindow(aWindow), aWindow)
        XCTAssertThrowsError(try controller.click(window: aWindow, x: 10, y: 40)) { error in
            XCTAssertEqual(error as? SurfaceControlError, .notFocused)
        }
        let aScope = AccessibilityScope(pid: primary.pid, processStartID: aWindow.processStartID, window: aWindow)
        let bScope = AccessibilityScope(pid: primary.pid, processStartID: bWindow.processStartID, window: bWindow)
        let appScope = AccessibilityScope(pid: primary.pid, processStartID: aWindow.processStartID)
        let observer = SystemAccessibilityObserver(options: try AccessibilityOptions(includeText: true))

        let app = try observer.observe(scope: appScope)
        _ = try element("fixture.button.A", in: app)
        let appButton = try element("fixture.button.B", in: app)

        let a = try observer.observe(scope: aScope)
        let b = try observer.observe(scope: bScope)
        XCTAssertEqual(a.elements.filter { $0.parent == nil }.count, 1)
        XCTAssertFalse(a.elements.contains { $0.attributes[kAXIdentifierAttribute] == .string("fixture.button.B") })
        let button = try element("fixture.button.A", in: a)
        let field = try element("fixture.field.A", in: a)
        let otherButton = try element("fixture.button.B", in: b)
        let otherField = try element("fixture.field.B", in: b)
        XCTAssertEqual(field.attributes[kAXValueAttribute], .string("Initial A"))
        XCTAssertTrue(field.writableAttributes.contains(kAXValueAttribute))
        XCTAssertTrue(button.actions.contains(kAXPressAction))

        let bounded = SystemAccessibilityObserver(options: try AccessibilityOptions(maxElements: 1))
        let partial = try bounded.observe(scope: aScope)
        XCTAssertEqual(partial.elements.count, 1)
        XCTAssertEqual(partial.status.state, "partial")
        XCTAssertGreaterThan(a.elements.count, partial.elements.count)

        try activate(secondary.pid)
        _ = try await wait(focusPath, "the other app comes to the front") { $0.active && frontmost($0.pid) }
        _ = try await wait(path, "the selected app resigns active") { !$0.active }
        let afterFocusChange = try observer.observe(scope: aScope)
        _ = try element("fixture.button.A", in: afterFocusChange)
        XCTAssertFalse(afterFocusChange.elements.contains {
            $0.attributes[kAXIdentifierAttribute] == .string("fixture.button.B")
        })

        assertError(.outOfScope) { try a.read(element: otherField.handle, attribute: kAXValueAttribute) }
        assertError(.outOfScope) { try a.set(element: otherField.handle, attribute: kAXValueAttribute, value: .string("Denied")) }
        assertError(.outOfScope) { try a.perform(element: otherButton.handle, action: kAXPressAction) }
        XCTAssertEqual(try b.read(element: otherField.handle, attribute: kAXValueAttribute), .string("Initial B"))

        let expiredApp = AccessibilityScope(pid: primary.pid, processStartID: "\(primary.pid):0.000000")
        assertError(.staleReference) { try observer.observe(scope: expiredApp) }
        let mixedScope = AccessibilityScope(pid: secondary.pid, processStartID: aWindow.processStartID, window: aWindow)
        assertError(.invalidInput) { try observer.observe(scope: mixedScope) }

        try a.set(element: field.handle, attribute: kAXValueAttribute, value: .string("Updated A"))
        XCTAssertEqual(try a.read(element: field.handle, attribute: kAXValueAttribute), .string("Updated A"))
        try a.perform(element: button.handle, action: kAXPressAction)
        let pressed = try await wait(path, "the original button receives the press") {
            $0.windows["A"]?.counts["press"] == 1
        }
        XCTAssertEqual(pressed.windows["B"]?.counts["press", default: 0], 0)
        XCTAssertEqual(try read(focusPath).windows["A"]?.counts["press", default: 0], 0)

        command("replace", window: "A", path: path)
        _ = try await wait(path, "the button is replaced in place") {
            $0.windows["A"]?.buttonGeneration == 2
        }
        let updated = try observer.observe(scope: aScope)
        let replacement = try element("fixture.button.A", in: updated)
        for attribute in [kAXRoleAttribute, kAXTitleAttribute, kAXPositionAttribute, kAXSizeAttribute] {
            XCTAssertEqual(replacement.attributes[attribute], button.attributes[attribute])
        }
        assertError(.staleReference) { try a.read(element: button.handle, attribute: kAXTitleAttribute) }
        assertError(.staleReference) { try a.perform(element: button.handle, action: kAXPressAction) }
        try updated.perform(element: replacement.handle, action: kAXPressAction)
        _ = try await wait(path, "the replacement receives its own press") { $0.windows["A"]?.counts["press"] == 2 }

        command("close", window: "A", path: path)
        _ = try await wait(path, "A closes") { $0.windows["A"] == nil }
        for _ in 0..<100 where (try? controller.currentWindow(aWindow)) != nil { // macOS lists it while it fades away
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        XCTAssertThrowsError(try controller.currentWindow(aWindow)) { error in
            XCTAssertEqual(error as? SurfaceControlError, .staleReference)
        }
        assertError(.staleReference) { try updated.perform(element: replacement.handle, action: kAXPressAction) }
        assertError(.staleReference) { try a.set(element: field.handle, attribute: kAXValueAttribute, value: .string("Too late")) }
        assertError(.staleReference) { try observer.observe(scope: aScope) }

        command("quit", window: "B", path: path)
        _ = try await wait(path, "the selected app exits") { state in
            NSRunningApplication(processIdentifier: pid_t(state.pid))?.isTerminated != false
        }
        assertError(.staleReference) { try app.perform(element: appButton.handle, action: kAXPressAction) }
    }

    private func element(_ identifier: String, in observation: ScopedAccessibilityObservation) throws -> ScopedAccessibilityElement {
        let matches = observation.elements.filter { $0.attributes[kAXIdentifierAttribute] == .string(identifier) }
        XCTAssertEqual(matches.count, 1, "the observation contains one \(identifier)")
        return try XCTUnwrap(matches.first)
    }

    private func window(_ name: String, in state: State) throws -> WindowInfo {
        let expected = try XCTUnwrap(state.windows[name])
        let snapshot = try SystemSurfaceObserver().observe()
        return try XCTUnwrap(snapshot.windows.first { observed in
            observed.pid == state.pid &&
                observed.id == opaqueSurfaceID("window", String(state.pid), observed.processStartID, String(expected.number))
        })
    }

    private func activate(_ pid: Int) throws {
        let bundle = try XCTUnwrap(NSRunningApplication(processIdentifier: pid_t(pid))?.bundleURL)
        let open = try Process.run(URL(fileURLWithPath: "/usr/bin/open"), arguments: [bundle.path])
        open.waitUntilExit()
        XCTAssertEqual(open.terminationStatus, 0)
    }

    private func frontmost(_ pid: Int) -> Bool {
        NSWorkspace.shared.frontmostApplication?.processIdentifier == pid_t(pid)
    }

    private func command(_ command: String, window: String, path: String) {
        DistributedNotificationCenter.default().postNotificationName(.init("ext.surface.live.accessibility.command"),
            object: path, userInfo: ["command": command, "window": window], deliverImmediately: true)
    }

    private func read(_ path: String) throws -> State {
        try JSONDecoder().decode(State.self, from: Data(contentsOf: URL(fileURLWithPath: path)))
    }

    private func wait(_ path: String, _ description: String, until ready: (State) -> Bool) async throws -> State {
        let deadline = ProcessInfo.processInfo.systemUptime + 5
        while ProcessInfo.processInfo.systemUptime < deadline {
            if let state = try? read(path), ready(state) { return state }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTFail("timed out waiting for \(description)")
        throw CocoaError(.fileReadUnknown)
    }

    private func assertError<Result>(_ expected: AccessibilityControlError, file: StaticString = #filePath, line: UInt = #line,
                                     _ operation: () throws -> Result) {
        XCTAssertThrowsError(try operation(), file: file, line: line) { error in
            XCTAssertEqual(error as? AccessibilityControlError, expected, file: file, line: line)
        }
    }
}
#endif
