#if os(macOS)
import CoreGraphics
import ExtPluginGuest
import ExtPluginPeer
import ExtSystem
import ExtPointerPeer
import XCTest

private final class PointerRecorder: DisplayPointerEvents, @unchecked Sendable {
    let display = PointerDisplay(id: "selected", x: -100, y: 50, width: 100, height: 50)
    let lock = NSLock()
    private var recorded: [DesktopPointerEvent] = []
    var events: [DesktopPointerEvent] { lock.lock(); defer { lock.unlock() }; return recorded }
    func displays() throws -> [PointerDisplay] { [display] }
    func inputAllowed() -> Bool { true }
    func displayBounds() throws -> CGRect { CGRect(x: -100, y: 50, width: 100, height: 50) }
    func post(_ event: DesktopPointerEvent) throws { lock.lock(); recorded.append(event); lock.unlock() }
}
private actor PointerOwner {
    var allowed = false
    func allow() { allowed = true }
    func approve(_ grant: DisplayPointerApproval) throws {
        guard allowed, grant.display.id == "selected" else { throw RemoteError(code: "denied", message: "owner denied display") }
    }
}
final class DisplayPointerHostTests: XCTestCase {
    private let identity = Identity(id: "fixture/pointer", revision: "fixture-1")
    func testOwnerGrantOperationBoundsRevocationAndDisconnect() async throws {
        let native = PointerRecorder(), owner = PointerOwner()
        let host = DisplayPointerHost(pointer: .init(events: native)) { try await owner.approve($0) }
        let service = try await host.makeService(identity: identity) { _ in }
        let rawDisplay = try JSONSerialization.jsonObject(with: JSONEncoder().encode(native.display))
        let open: [String: Any] = ["display": rawDisplay, "operations": ["move", "down", "up"], "leaseMilliseconds": 30_000]
        try await expect("denied", service, "session.open", open)
        XCTAssertTrue(native.events.isEmpty)
        struct LeaseCases: Decodable {
            struct Sample: Decodable { let value: Int; let valid: Bool }
            let leases: [Sample]
        }
        let root = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        let cases = try JSONDecoder().decode(LeaseCases.self, from: Data(contentsOf: root.appendingPathComponent("tests/fixtures/system/pointer/v1/cases.json")))
        for sample in cases.leases {
            var request = open; request["leaseMilliseconds"] = sample.value
            try await expect(sample.valid ? "denied" : "invalid", service, "session.open", request)
        }
        await owner.allow()
        var invalid = open; invalid["leaseMilliseconds"] = 60_001
        try await expect("invalid", service, "session.open", invalid)
        let selection = try await invoke(service, "session.open", open)
        let handle = try XCTUnwrap(selection["handle"] as? String)
        let point = ["x": 1, "y": 2]
        try await expect("busy", service, "session.open", open)
        try await expect("denied", service, "session.scroll", ["handle": handle, "point": point, "deltaX": 0, "deltaY": 1])
        _ = try await invoke(service, "session.down", ["handle": handle, "point": point, "button": "left"])
        try await host.revokeAll()
        XCTAssertEqual(native.events, [.down(button: .left, x: -99, y: 52), .up(button: .left, x: -99, y: 52)])
        try await expect("stale", service, "session.move", ["handle": handle, "point": point])
        let next = try await invoke(service, "session.open", open)
        let nextHandle = try XCTUnwrap(next["handle"] as? String)
        XCTAssertNotEqual(nextHandle, handle)
        _ = try await invoke(service, "session.down", ["handle": nextHandle, "point": point, "button": "right"])
        // The app's authenticated connection closes: the owner closes its host.
        try await host.close()
        XCTAssertEqual(native.events.last, .up(button: .right, x: -99, y: 52))
        try await expect("closed", service, "session.move", ["handle": nextHandle, "point": point])
    }
    func testNativeLeaseExpiryReleasesWithoutAnotherCall() async throws {
        let native = PointerRecorder()
        let host = DisplayPointerHost(pointer: .init(events: native)) { _ in }
        let service = try await host.makeService(identity: identity) { _ in }
        let selection = try await invoke(service, "session.open", [
            "display": try JSONSerialization.jsonObject(with: JSONEncoder().encode(native.display)),
            "operations": ["down", "up"], "leaseMilliseconds": 200])
        let handle = try XCTUnwrap(selection["handle"] as? String)
        _ = try await invoke(service, "session.down", ["handle": handle, "point": ["x": 1, "y": 2], "button": "left"])
        for _ in 0..<200 {
            if native.events.count >= 2 { break }
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        XCTAssertEqual(native.events.last, .up(button: .left, x: -99, y: 52))
        let state = try await invoke(service, "session.describe", ["handle": handle])
        XCTAssertEqual(state["closed"] as? Bool, true)
        try await expect("closed", service, "session.up", ["handle": handle, "point": ["x": 1, "y": 2], "button": "left"])
        try await host.close()
    }
    private func expect(_ code: String, _ service: PeerService, _ operation: String, _ input: [String: Any]) async throws {
        do { _ = try await invoke(service, operation, input); XCTFail("expected \(code)") }
        catch let error as RemoteError { XCTAssertEqual(error.code, code) }
    }
    private func invoke(_ service: PeerService, _ operation: String, _ input: [String: Any]) async throws -> [String: Any] {
        let clock = ISO8601DateFormatter()
        let request: [String: Any] = ["apiVersion": "ext.io.pc/v1", "id": UUID().uuidString,
            "plugin": ["id": identity.id, "revision": identity.revision], "contract": ["name": DisplayPointerHost.name, "version": DisplayPointerHost.version],
            "operation": operation, "payload": input, "deadline": clock.string(from: Date().addingTimeInterval(5))]
        let response = try await service.invoke(JSONSerialization.data(withJSONObject: request))
        let frame = try XCTUnwrap(JSONSerialization.jsonObject(with: response) as? [String: Any])
        if let error = frame["error"] { throw try JSONDecoder().decode(RemoteError.self, from: JSONSerialization.data(withJSONObject: error)) }
        return try XCTUnwrap(frame["payload"] as? [String: Any])
    }
}
#endif
