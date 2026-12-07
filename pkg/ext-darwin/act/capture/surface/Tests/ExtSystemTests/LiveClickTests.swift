#if os(macOS)
import AppKit
import XCTest
@testable import ExtSystem

/// The live regression test of issue 277: a selected-window click reaches that AppKit window and
/// no other. It runs only under scripts/surface-click-darwin.sh, which launches the two-window app
/// in Tests/LiveClick and sets EXT_SURFACE_LIVE_STATE; it needs a logged-in session with
/// Accessibility and Screen Recording granted to the process running the tests.
@MainActor
final class LiveClickTests: XCTestCase {
    private struct State: Decodable {
        struct Window: Decodable {
            let number: Int
            let key: Bool
            let bounds: SurfaceBounds
            let downs: Int
            let hits: Int
        }

        let pid: Int
        let active: Bool
        let unrouted: Int
        let windows: [String: Window]
    }

    private var statePath: String!

    override func setUp() async throws {
        guard let path = ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_STATE"], !path.isEmpty else {
            throw XCTSkip("set by scripts/surface-click-darwin.sh")
        }
        statePath = path
    }

    func testClickReachesOnlyTheFocusedWindow() async throws {
        guard #available(macOS 14.0, *) else { throw XCTSkip("window capture needs macOS 14") }
        for name in ["A", "B", "A", "B"] {
            let other = name == "A" ? "B" : "A"
            let state = try await focus(name)
            let target = try window(name, in: state)

            let controller = SystemSurfaceController()
            let capture = try await controller.capture(window: target)
            let marker = try markerCenter(capture, window: target)
            try controller.click(window: target, x: marker.x, y: marker.y)

            let after = try await wait { $0.windows[name]!.downs > 0 || $0.windows[other]!.downs > 0 || $0.unrouted > 0 }
            XCTAssertEqual(after.windows[name]!.downs, 1, "\(name) receives the click")
            XCTAssertEqual(after.windows[name]!.hits, 1, "the click lands on \(name)'s marker")
            XCTAssertEqual(after.windows[other]!.downs, 0, "\(other) receives nothing")
            XCTAssertEqual(after.unrouted, 0, "no event reaches the app without a window")
        }
    }

    func testClickRefusesAWindowThatIsNotFocused() async throws {
        let state = try await focus("A")
        let background = try window("B", in: state)
        XCTAssertThrowsError(try SystemSurfaceController().click(window: background, x: 10, y: 40)) { error in
            XCTAssertEqual(error as? SurfaceControlError, .notFocused)
        }
        let moved = try window("A", in: state)
        let stale = WindowInfo(id: moved.id, pid: moved.pid, processStartID: moved.processStartID,
                               bounds: SurfaceBounds(x: moved.bounds.x + 1, y: moved.bounds.y,
                                                     width: moved.bounds.width, height: moved.bounds.height),
                               onScreen: true)
        XCTAssertThrowsError(try SystemSurfaceController().click(window: stale, x: 10, y: 40)) { error in
            XCTAssertEqual(error as? SurfaceControlError, .staleReference)
        }
        try await Task.sleep(nanoseconds: 300_000_000)
        let after = try read()
        XCTAssertEqual(after.windows["A"]!.downs + after.windows["B"]!.downs + after.unrouted, 0)
    }

    /// Brings the app to the front through LaunchServices, since macOS may refuse an app that
    /// activates itself from the background, and makes the named window key.
    private func focus(_ name: String) async throws -> State {
        let bundle = try XCTUnwrap(NSRunningApplication(processIdentifier: pid_t(try read().pid))?.bundleURL)
        let open = try Process.run(URL(fileURLWithPath: "/usr/bin/open"), arguments: [bundle.path])
        open.waitUntilExit()
        post("ext.surface.live.focus", name)
        _ = try await wait { $0.active && $0.windows[name]!.key }
        post("ext.surface.live.reset", nil)
        return try await wait { state in state.windows.values.allSatisfy { $0.downs == 0 } && state.unrouted == 0 && state.windows[name]!.key }
    }

    private func window(_ name: String, in state: State) throws -> WindowInfo {
        let expected = try XCTUnwrap(state.windows[name])
        let snapshot = try SystemSurfaceObserver().observe()
        let matches = snapshot.windows.filter { $0.pid == state.pid && $0.bounds == expected.bounds }
        XCTAssertEqual(matches.count, 1, "one observed window is \(name)")
        return try XCTUnwrap(matches.first)
    }

    /// Finds the red marker in a capture and maps its centre from pixels to window-local points.
    private func markerCenter(_ capture: SurfaceCapture, window: WindowInfo) throws -> SurfacePoint {
        let image = try XCTUnwrap(NSBitmapImageRep(data: capture.data))
        var minX = Int.max, minY = Int.max, maxX = -1, maxY = -1
        for y in 0..<image.pixelsHigh {
            for x in 0..<image.pixelsWide {
                guard let color = image.colorAt(x: x, y: y)?.usingColorSpace(.sRGB),
                      color.redComponent > 0.8, color.greenComponent < 0.35, color.blueComponent < 0.35 else { continue }
                minX = min(minX, x); maxX = max(maxX, x)
                minY = min(minY, y); maxY = max(maxY, y)
            }
        }
        XCTAssertGreaterThanOrEqual(maxX, 0, "the capture shows the marker")
        let scaleX = Double(capture.width) / Double(window.bounds.width)
        let scaleY = Double(capture.height) / Double(window.bounds.height)
        return SurfacePoint(x: Int((Double(minX + maxX) / 2 / scaleX).rounded()),
                            y: Int((Double(minY + maxY) / 2 / scaleY).rounded()))
    }

    private func post(_ name: String, _ object: String?) {
        DistributedNotificationCenter.default().postNotificationName(.init(name), object: object, userInfo: nil,
                                                                     deliverImmediately: true)
    }

    private func read() throws -> State {
        try JSONDecoder().decode(State.self, from: Data(contentsOf: URL(fileURLWithPath: statePath)))
    }

    private func wait(_ ready: (State) -> Bool) async throws -> State {
        let deadline = Date().addingTimeInterval(3)
        while true {
            if let state = try? read(), ready(state) { return state }
            guard Date() < deadline else { return try read() }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
    }
}
#endif
