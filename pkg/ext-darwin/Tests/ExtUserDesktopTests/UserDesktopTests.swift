#if os(macOS)
import ExtSurface
import Foundation
import XCTest
@testable import ExtUserDesktop

/// What crosses between Swift, the ledger and the engine. The rules themselves are tested in C.
final class UserDesktopTests: XCTestCase {
    private var windows = ""
    private var state = "complete"
    private let features = SurfaceSessionFeatures(capture: .denied, pointer: .available, keyboard: .unsupported,
                                                  accessibility: .unsupported, inputKinds: [.pointerClick])

    private func desktop() throws -> UserDesktop {
        try UserDesktop(features: { self.features }, look: { _ in
            Data(#"{"displays":[{"id":"display:1","bounds":{"x":0,"y":0,"width":800,"height":600},"primary":true}],"windows":[\#(self.windows)],"focused":"window:a","display_status":{"state":"complete"},"window_status":{"state":"\#(self.state)","detail":"no screen"}}"#.utf8)
        })
    }

    private func window(_ id: String) -> String {
        #"{"id":"window:\#(id)","pid":7,"process_start_id":"é","bounds":{"x":0,"y":0,"width":80,"height":60},"on_screen":true}"#
    }

    private func call(_ desktop: UserDesktop, _ operation: String, _ request: [String: Any] = [:]) throws -> [String: Any] {
        let answer = try desktop.call(operation: operation, request: JSONSerialization.data(withJSONObject: request), withinMS: 5_000)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: answer) as? [String: Any])
    }

    private func assertError<T>(_ code: String, _ message: String? = nil, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) {
            XCTAssertEqual(($0 as? UserDesktopError)?.code, code, line: line)
            if let message { XCTAssertEqual(($0 as? UserDesktopError)?.message, message, line: line) }
        }
    }

    func testFollowsTheWindows() throws {
        windows = window("a")
        let desktop = try desktop()
        let attached = try call(desktop, "attach")
        let handle = try XCTUnwrap(attached["desktop"] as? String)
        XCTAssertEqual((attached["features"] as? [String: Any])?["capture"] as? String, "denied")
        XCTAssertNil(attached["boundary"])

        let list = try XCTUnwrap(call(desktop, "windows", ["desktop": handle, "limit": 9])["windows"] as? [[String: Any]])
        XCTAssertEqual(list.map { $0["process_start_id"] as? String }, ["é"])
        XCTAssertEqual(desktop.windowID(handle: try XCTUnwrap(list[0]["window"] as? String)), "window:a")
        XCTAssertNil(desktop.windowID(handle: handle))

        windows = window("a") + "," + window("b")
        let wait: [String: Any] = ["desktop": handle, "events": ["window-opened", "window-focused"], "limit": 9, "timeout_ms": 1_000]
        let events = try XCTUnwrap(call(desktop, "wait", wait)["events"] as? [[String: Any]])
        XCTAssertEqual(events.map { $0["kind"] as? String }, ["window-focused", "window-opened"])

        XCTAssertTrue(try call(desktop, "detach", ["desktop": handle]).isEmpty)
        assertError("stale") { try call(desktop, "windows", ["desktop": handle, "limit": 9]) }
    }

    func testReportsWhyThereIsNoDesktop() throws {
        let desktop = try desktop()
        state = "unsupported"
        assertError("unsupported", "no screen") { try call(desktop, "attach") }
        state = "permission-denied"
        assertError("denied") { try call(desktop, "attach") }
        state = "unavailable"
        assertError("unavailable") { try call(desktop, "attach") }
        state = "complete"
        windows = "nonsense"
        assertError("unavailable") { try call(desktop, "attach") }
        assertError("unsupported") { try call(desktop, "create", ["width": 1, "height": 1, "scale": 1, "timeout_ms": 1]) }
    }

    /// The real desktop, where there is one: a hosted runner may have no session to look at.
    func testThisMac() throws {
        let desktop = try UserDesktop(features: { self.features })
        do {
            let handle = try XCTUnwrap(call(desktop, "attach")["desktop"] as? String)
            _ = try call(desktop, "windows", ["desktop": handle, "limit": 256])
        } catch let error as UserDesktopError where error.code == "unavailable" {
            throw XCTSkip(error.message)
        }
    }
}
#endif
