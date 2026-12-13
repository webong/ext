#if os(macOS)
import ExtPluginGuest
import ExtPluginPeer
import ExtSystem
import XCTest
@testable import ExtAppleEventPeer

final class AppleEventCommandHostTests: XCTestCase {
    private let identity = Identity(id: "fixture/apple-event", revision: "v1")
    private let target = AppleEventTarget(bundleIdentifier: "dev.ext.fixture.receiver", processIdentifier: 123, launchMilliseconds: 1)
    private var command: AppleEventCommand {
        AppleEventCommand(id: "echo", eventClass: "ExT1", eventID: "echo",
            parameters: [.init(name: "text", keyword: "----", type: .string)], replyType: .string,
            maxArgumentBytes: 128, maxReplyBytes: 128)
    }

    func testTypedValuesUseSharedFixtures() throws {
        var root = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        while !FileManager.default.fileExists(atPath: root.appendingPathComponent("go.work").path), root.path != "/" {
            root.deleteLastPathComponent()
        }
        let data = try Data(contentsOf: root.appendingPathComponent("tests/fixtures/system/appleevent/v1/values.json"))
        let fixture = try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
        for item in try XCTUnwrap(fixture["cases"] as? [[String: Any]]) {
            let bytes = try JSONSerialization.data(withJSONObject: item["value"]!)
            let decoded = try? JSONDecoder().decode(AppleEventContract.Value.self, from: bytes)
            XCTAssertEqual(decoded != nil, item["valid"] as? Bool, item["name"] as? String ?? "fixture")
            if let decoded {
                XCTAssertEqual(try JSONDecoder().decode(AppleEventContract.Value.self, from: JSONEncoder().encode(decoded)), decoded)
            }
        }
    }

    func testOwnerMappingsDenialBoundsAndDetach() async throws {
        let approval = Approval()
        let received = Received()
        let host = AppleEventCommandHost(approve: { call in
            guard await approval.isAllowed else { throw RemoteError(code: "denied", message: "owner denied command") }
            XCTAssertEqual(call.command, "echo")
            XCTAssertEqual(call.target, self.target)
        }, send: { target, command, arguments, timeout in
            XCTAssertEqual(target, self.target)
            XCTAssertEqual(command.eventClass, "ExT1")
            XCTAssertEqual(command.eventID, "echo")
            XCTAssertEqual(arguments, [.init(keyword: "----", value: .string("approved"))])
            XCTAssertGreaterThan(timeout, 0)
            XCTAssertLessThanOrEqual(timeout, 5)
            received.append()
            return .string("reply")
        })
        try await host.register(command, target: target)
        let service = try await host.makeService(identity: identity) { _ in }
        let handle = try await selection(service)
        let arguments: [String: Any] = ["text": ["type": "string", "value": "approved"]]
        var input: [String: Any] = ["command": "echo", "handle": handle, "arguments": arguments]
        try await expect("denied", service, input)
        XCTAssertEqual(received.count, 0)
        await approval.allow()
        input["target"] = "control"
        try await expect("invalid", service, input)
        input.removeValue(forKey: "target")
        input["command"] = "unconfigured"
        try await expect("denied", service, input)
        input["command"] = "echo"
        input["arguments"] = ["text": ["type": "integer", "value": 12]]
        try await expect("invalid", service, input)
        input["arguments"] = ["text": ["type": "string", "value": String(repeating: "x", count: 129)]]
        try await expect("too_large", service, input)
        XCTAssertEqual(received.count, 0)
        input["arguments"] = arguments
        let result = try await invoke(service, AppleEventContract.invoke, input)
        XCTAssertEqual(try JSONDecoder().decode(AppleEventContract.Value.self, from: result), .init(.string("reply")))
        XCTAssertEqual(received.count, 1)
        try await host.register(command, target: target)
        try await expect("stale", service, input)
        await host.unregister(command: "echo")
        try await expect("denied", service, input)
        await host.close()
        try await expect("closed", service, input)
        XCTAssertEqual(received.count, 1)
    }

    func testPendingApprovalCannotOutliveRegistration() async throws {
        let gate = ApprovalGate()
        let received = Received()
        let host = AppleEventCommandHost(approve: { _ in await gate.wait() }, send: { _, _, _, _ in
            received.append(); return .string("unexpected")
        })
        try await host.register(command, target: target)
        let service = try await host.makeService(identity: identity) { _ in }
        let handle = try await selection(service)
        let pending = Task {
            try await self.invoke(service, AppleEventContract.invoke, [
                "command": "echo", "handle": handle, "arguments": ["text": ["type": "string", "value": "approved"]],
            ])
        }
        for _ in 0..<100 {
            if await gate.waiting { break }
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        let waiting = await gate.waiting
        XCTAssertTrue(waiting)
        await host.unregister(command: "echo")
        await gate.resume()
        do { _ = try await pending.value; XCTFail("detached approval dispatched") }
        catch let error as RemoteError { XCTAssertEqual(error.code, "stale") }
        XCTAssertEqual(received.count, 0)
    }

    func testNativeFailuresStayTypedAndPrivate() async throws {
        for failure in [SystemAppleEventError.denied, .targetUnavailable, .timeout, .tooLarge, .unsupportedReply, .nativeFailure] {
            let host = AppleEventCommandHost(approve: { _ in }, send: { _, _, _, _ in throw failure })
            try await host.register(command, target: target)
            let service = try await host.makeService(identity: identity) { _ in }
            let handle = try await selection(service)
            try await expect(failure.code, service, ["command": "echo", "handle": handle,
                "arguments": ["text": ["type": "string", "value": "approved"]]])
            await host.close()
        }
    }

    private func selection(_ service: PeerService) async throws -> String {
        let bytes = try await invoke(service, AppleEventContract.describe, [:])
        let object = try XCTUnwrap(JSONSerialization.jsonObject(with: bytes) as? [String: Any])
        let commands = try XCTUnwrap(object["commands"] as? [[String: Any]])
        XCTAssertEqual(commands.count, 1)
        XCTAssertEqual(commands[0]["id"] as? String, "echo")
        let metadata = try XCTUnwrap(commands[0]["target"] as? [String: Any])
        XCTAssertEqual(metadata["bundleIdentifier"] as? String, target.bundleIdentifier)
        return try XCTUnwrap(commands[0]["handle"] as? String)
    }

    private func expect(_ code: String, _ service: PeerService, _ input: [String: Any]) async throws {
        do { _ = try await invoke(service, AppleEventContract.invoke, input); XCTFail("expected \(code)") }
        catch let error as RemoteError { XCTAssertEqual(error.code, code) }
    }

    private func invoke(_ service: PeerService, _ operation: String, _ input: [String: Any]) async throws -> Data {
        let formatter = ISO8601DateFormatter()
        let frame: [String: Any] = ["apiVersion": "ext.io.pc/v1", "id": UUID().uuidString,
            "deadline": formatter.string(from: Date().addingTimeInterval(5)),
            "plugin": ["id": identity.id, "revision": identity.revision],
            "contract": ["name": AppleEventContract.name, "version": AppleEventContract.version],
            "operation": operation, "payload": input]
        let bytes = try await service.invoke(JSONSerialization.data(withJSONObject: frame))
        let response = try XCTUnwrap(JSONSerialization.jsonObject(with: bytes) as? [String: Any])
        if let error = response["error"] {
            throw try JSONDecoder().decode(RemoteError.self, from: JSONSerialization.data(withJSONObject: error))
        }
        return try JSONSerialization.data(withJSONObject: response["payload"]!, options: [.fragmentsAllowed])
    }
}

private actor Approval {
    var isAllowed = false
    func allow() { isAllowed = true }
}
private actor ApprovalGate {
    var waiting = false
    var continuation: CheckedContinuation<Void, Never>?
    func wait() async {
        waiting = true
        await withCheckedContinuation { continuation = $0 }
    }
    func resume() { continuation?.resume(); continuation = nil }
}
private final class Received: @unchecked Sendable {
    private let lock = NSLock()
    private var value = 0
    var count: Int { lock.lock(); defer { lock.unlock() }; return value }
    func append() { lock.lock(); value += 1; lock.unlock() }
}
#endif
