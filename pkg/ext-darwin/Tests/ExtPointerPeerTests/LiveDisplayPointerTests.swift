#if os(macOS)
import AppKit
import ApplicationServices
import CoreGraphics
import ExtPluginGuest
import ExtPluginPeer
import ExtPointerPeer
import ExtSystem
import XCTest

@MainActor
final class LiveDisplayPointerTests: XCTestCase {
    private struct State: Decodable {
        struct Window: Decodable { let key: Bool; let bounds: SurfaceBounds; let counts: [String: Int] }
        let pid: Int
        let active: Bool
        let windows: [String: Window]
    }
    private var path: String!
    private let identity = Identity(id: "fixture/native-pointer", revision: "fixture-1")
    override func setUp() async throws {
        guard let path = ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_STATE"] else {
            throw XCTSkip("run scripts/surface-click-darwin.sh --display-pointer")
        }
        self.path = path
        guard AXIsProcessTrusted() else { XCTFail("the fixture runner requires Accessibility permission"); throw DesktopPointerError.permissionDenied }
    }
    func testNativeDragGrantLeaseRevocationAndDisconnect() async throws {
        let original = CGEvent(source: nil)?.location
        defer { if let original { CGWarpMouseCursorPosition(original) } }
        let running = try XCTUnwrap(NSRunningApplication(processIdentifier: pid_t(try read().pid)))
        let app = try XCTUnwrap(running.bundleURL)
        let opening = try Process.run(URL(fileURLWithPath: "/usr/bin/open"), arguments: [app.path]); opening.waitUntilExit()
        running.activate(options: [.activateIgnoringOtherApps])
        _ = AXUIElementSetAttributeValue(AXUIElementCreateApplication(running.processIdentifier), kAXFrontmostAttribute as CFString, kCFBooleanTrue)
        DistributedNotificationCenter.default().postNotificationName(.init("ext.surface.live.focus"), object: "A", deliverImmediately: true)
        let state = try await wait { $0.active && $0.windows["A"]!.key }
        DistributedNotificationCenter.default().postNotificationName(.init("ext.surface.live.reset"), object: nil, deliverImmediately: true)
        _ = try await wait { $0.windows.values.allSatisfy { $0.counts.values.reduce(0, +) == 0 } }
        let window = try XCTUnwrap(state.windows["A"])
        let native = SystemDisplayPointer()
        let displays = try native.displays()
        let display = try XCTUnwrap(displays.first { d in
            Int(window.bounds.x) + 40 >= d.x && Int(window.bounds.y) + 60 >= d.y &&
            Int(window.bounds.x) + 80 < d.x + d.width && Int(window.bounds.y) + 90 < d.y + d.height
        })
        if displays.count > 1 {
            let control = try XCTUnwrap(state.windows["B"])
            XCTAssertTrue(displays.contains { d in d.id != display.id &&
                Int(control.bounds.x) >= d.x && Int(control.bounds.y) >= d.y &&
                Int(control.bounds.x + control.bounds.width) <= d.x + d.width &&
                Int(control.bounds.y + control.bounds.height) <= d.y + d.height
            }, "the control must occupy the second display")
        }
        let start = ["x": Int(window.bounds.x) + 40 - display.x, "y": Int(window.bounds.y) + 60 - display.y]
        let end = ["x": Int(window.bounds.x) + 80 - display.x, "y": Int(window.bounds.y) + 90 - display.y]
        let owner = NativePointerOwner()
        let host = DisplayPointerHost { grant in try await owner.approve(grant, display: display) }
        let service = try await host.makeService(identity: identity) { _ in }
        let raw = try JSONSerialization.jsonObject(with: JSONEncoder().encode(display))
        func open(_ milliseconds: Int) async throws -> String {
            let value = try await self.call(service, "session.open", ["display": raw, "operations": ["move", "down", "up", "drag", "scroll"], "leaseMilliseconds": milliseconds])
            return try XCTUnwrap(value["handle"] as? String)
        }
        do { _ = try await open(5_000); XCTFail("unapproved display admitted input") }
        catch let error as RemoteError { XCTAssertEqual(error.code, "denied") }
        XCTAssertEqual(try read().windows["A"]!.counts["down", default: 0], 0)
        await owner.allow()
        let handle = try await open(5_000)
        _ = try await call(service, "session.drag", ["handle": handle, "point": start, "end": end, "button": "left"])
        var observed = try await wait { $0.windows["A"]!.counts["up", default: 0] >= 1 }
        XCTAssertGreaterThanOrEqual(observed.windows["A"]!.counts["dragged", default: 0], 1)
        XCTAssertFalse(CGEventSource.buttonState(.combinedSessionState, button: .left))
        _ = try await call(service, "session.scroll", ["handle": handle, "point": end, "deltaX": 0, "deltaY": -5])
        _ = try await wait { $0.windows["A"]!.counts["scroll", default: 0] >= 1 }
        _ = try await call(service, "session.down", ["handle": handle, "point": start, "button": "left"])
        _ = try await wait { $0.windows["A"]!.counts["down", default: 0] >= 2 }
        try await host.revokeAll()
        _ = try await wait { $0.windows["A"]!.counts["up", default: 0] >= 2 }
        XCTAssertFalse(CGEventSource.buttonState(.combinedSessionState, button: .left))
        let expiring = try await open(500)
        _ = try await call(service, "session.down", ["handle": expiring, "point": start, "button": "left"])
        _ = try await wait { $0.windows["A"]!.counts["up", default: 0] >= 3 }
        XCTAssertFalse(CGEventSource.buttonState(.combinedSessionState, button: .left))
        let final = try await open(5_000)
        _ = try await call(service, "session.down", ["handle": final, "point": start, "button": "left"])
        _ = try await wait { $0.windows["A"]!.counts["down", default: 0] >= 4 }
        try await host.close() // the app's owner-connection disconnect hook
        observed = try await wait { $0.windows["A"]!.counts["up", default: 0] >= 4 }
        XCTAssertFalse(CGEventSource.buttonState(.combinedSessionState, button: .left))
        for kind in ["down", "up", "dragged", "scroll"] { XCTAssertEqual(observed.windows["B"]!.counts[kind, default: 0], 0) }
        do { _ = try await call(service, "session.move", ["handle": final, "point": end]); XCTFail("stopped host accepted input") }
        catch let error as RemoteError { XCTAssertEqual(error.code, "closed") }
        print("Native display pointer: actual drag/scroll, owner denial, lease expiry, revocation and disconnect released held input; control received zero input. Active displays: \(displays.count).")
    }
    private func read() throws -> State { try JSONDecoder().decode(State.self, from: Data(contentsOf: URL(fileURLWithPath: path))) }
    private func wait(file: StaticString = #filePath, line: UInt = #line, _ ready: (State) -> Bool) async throws -> State {
        for _ in 0..<500 {
            let state = try read(); if ready(state) { return state }
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        let state = try read()
        XCTFail("Native pointer wait timed out: \(String(describing: state))", file: file, line: line)
        throw NSError(domain: "ExtDisplayPointerFixture", code: 1)
    }
    private func call(_ service: PeerService, _ operation: String, _ input: [String: Any]) async throws -> [String: Any] {
        let request: [String: Any] = ["apiVersion": "ext.io.pc/v1", "id": UUID().uuidString, "plugin": ["id": identity.id, "revision": identity.revision],
            "contract": ["name": DisplayPointerHost.name, "version": DisplayPointerHost.version], "operation": operation, "payload": input,
            "deadline": ISO8601DateFormatter().string(from: Date().addingTimeInterval(5))]
        let response = try await service.invoke(JSONSerialization.data(withJSONObject: request))
        let object = try XCTUnwrap(JSONSerialization.jsonObject(with: response) as? [String: Any])
        if let error = object["error"] { throw try JSONDecoder().decode(RemoteError.self, from: JSONSerialization.data(withJSONObject: error)) }
        return try XCTUnwrap(object["payload"] as? [String: Any])
    }
}
private actor NativePointerOwner {
    var allowed = false
    func allow() { allowed = true }
    func approve(_ grant: DisplayPointerApproval, display: PointerDisplay) throws {
        guard allowed, grant.display == display else { throw RemoteError(code: "denied", message: "display grant denied") }
    }
}
#endif
