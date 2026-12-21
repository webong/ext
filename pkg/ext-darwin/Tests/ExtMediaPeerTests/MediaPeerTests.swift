import ExtMediaPeer
import ExtPluginGuest
import ExtPluginPeer
import Foundation
import XCTest

final class MediaPeerTests: XCTestCase {
    func testSelectionBoundsQueueAndRevocation() async throws {
        let released = expectation(description: "selected source released")
        let fixture = try MediaFixture()
        let peer = fixture.peer
        let source = try peer.approve(.init(id: "local", name: "Locally approved source",
                                            kinds: [.video, .appAudio], formats: [.jpeg, .floatPCM])) {
            released.fulfill()
        }

        let list = try await fixture.invoke("endpoints")
        XCTAssertEqual(list["maxSampleBytes"] as? Int, 262_144)
        XCTAssertEqual(list["idleTimeoutMs"] as? Int, 2_000)
        XCTAssertEqual((list["endpoints"] as? [[String: Any]])?.first?["id"] as? String, "local")
        try await fixture.expect("denied", "open", ["endpoint": "forced", "kinds": ["video"], "durationMs": 1_000])
        try await fixture.expect("denied", "open", ["endpoint": "local", "kinds": ["microphone"], "durationMs": 1_000])
        try await fixture.expect("invalid", "open", ["endpoint": "local", "kinds": ["video"], "durationMs": 300_001])
        try await fixture.expect("invalid", "open", ["endpoint": "local", "kinds": ["video"], "durationMs": 1_000,
                                                     "override": true])
        source.video(Data([1]), width: 32, height: 24)
        let session = try await fixture.open("local", kinds: ["video"])
        let pending = try await fixture.invoke("read", ["session": session])
        XCTAssertTrue(pending.isEmpty, "capture before selection is dropped")
        try await fixture.expect("busy", "open", ["endpoint": "local", "kinds": ["video"], "durationMs": 1_000])
        source.audio(Data(repeating: 1, count: 8), kind: .appAudio, format: .floatPCM, sampleRate: 48_000, channels: 2)
        source.video(Data([2]), width: 32, height: 24)
        source.video(Data([3]), width: 32, height: 24)
        source.video(Data(repeating: 9, count: MediaPeer.maxSampleBytes + 1), width: 32, height: 24)
        let read = try await fixture.invoke("read", ["session": session])
        let sample = try XCTUnwrap(read["sample"] as? [String: Any])
        XCTAssertEqual(sample["kind"] as? String, "video")
        XCTAssertEqual(sample["format"] as? String, "jpeg")
        XCTAssertEqual(sample["width"] as? Int, 32)
        XCTAssertEqual(sample["height"] as? Int, 24)
        XCTAssertEqual(sample["bytes"] as? String, Data([3]).base64EncodedString())
        XCTAssertEqual(sample["sequence"] as? Int, 1)
        let drained = try await fixture.invoke("read", ["session": session])
        XCTAssertTrue(drained.isEmpty)
        source.video(Data([4]), width: 32, height: 24)
        await peer.revoke(endpoint: "local")
        XCTAssertFalse(source.wants(.video))
        try await fixture.expect("canceled", "read", ["session": session])
        try await fixture.expect("denied", "open", ["endpoint": "local", "kinds": ["video"], "durationMs": 1_000])
        source.finish()
        await peer.close()
        await fulfillment(of: [released], timeout: 1)
    }

    func testStopTimeoutAndDisconnectReleaseTheirSources() async throws {
        let fixture = try MediaFixture()
        for reason in ["stop", "timeout", "disconnect"] {
            let released = expectation(description: "\(reason) source released")
            let source = try fixture.peer.approve(.init(id: reason, name: reason, kinds: [.appAudio], formats: [.signedPCM])) {
                released.fulfill()
            }
            let session = try await fixture.open(reason, kinds: ["appAudio"], durationMs: reason == "timeout" ? 100 : 5_000)
            source.audio(Data(repeating: 7, count: 5), kind: .appAudio, format: .signedPCM, sampleRate: 48_000, channels: 2)
            let read = try await fixture.invoke("read", ["session": session])
            XCTAssertTrue(read.isEmpty)
            source.audio(Data(repeating: 7, count: 8), kind: .appAudio, format: .signedPCM, sampleRate: 48_000, channels: 2)
            switch reason {
            case "stop": _ = try await fixture.invoke("stop", ["session": session])
            case "disconnect": await fixture.peer.close()
            default: break
            }
            await fulfillment(of: [released], timeout: 2)
            XCTAssertFalse(source.wants(.appAudio))
            if reason != "disconnect" { try await fixture.expect("canceled", "read", ["session": session]) }
        }
    }

    func testAdmissionDenialAndNativeEnd() async throws {
        let rejected = try MediaFixture { _ in throw RemoteError(code: "denied", message: "caller was not approved") }
        try await rejected.expect("denied", "endpoints", [:])
        let fixture = try MediaFixture()
        let released = expectation(description: "native source released")
        let source = try fixture.peer.approve(.init(id: "source", name: "Source", kinds: [.microphone], formats: [.floatPCM])) {
            released.fulfill()
        }
        let session = try await fixture.open("source", kinds: ["microphone"])
        source.audio(Data(repeating: 3, count: 8), kind: .microphone, format: .floatPCM, sampleRate: 48_000, channels: 2)
        source.finish()
        try await fixture.expect("canceled", "read", ["session": session])
        await fulfillment(of: [released], timeout: 1)
    }
}

struct MediaFixture {
    let identity = Identity(id: "fixture/media", revision: "test")
    let peer: MediaPeer

    init(authorize: @escaping @Sendable (Call) async throws -> Void = { _ in }) throws {
        peer = try MediaPeer(identity: identity, authorize: authorize)
    }

    func open(_ endpoint: String, kinds: [String], durationMs: Int = 5_000) async throws -> String {
        let response = try await invoke("open", ["endpoint": endpoint, "kinds": kinds, "durationMs": durationMs])
        return try XCTUnwrap(response["session"] as? String)
    }

    func expect(_ code: String, _ operation: String, _ body: [String: Any]) async throws {
        let response = try await send(operation, body)
        XCTAssertEqual((response["error"] as? [String: Any])?["code"] as? String, code, operation)
    }

    func invoke(_ operation: String, _ body: [String: Any] = [:]) async throws -> [String: Any] {
        let response = try await send(operation, body)
        return try XCTUnwrap(response["payload"] as? [String: Any], String(describing: response))
    }

    private func send(_ operation: String, _ body: [String: Any]) async throws -> [String: Any] {
        let timestamp = ISO8601DateFormatter()
        timestamp.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        let request = try JSONSerialization.data(withJSONObject: [
            "apiVersion": "ext.io.pc/v1", "id": UUID().uuidString,
            "plugin": ["id": identity.id, "revision": identity.revision],
            "contract": ["name": "ext.system.media", "version": "v1"],
            "surface": operation == "endpoints" ? "observation" : "action", "operation": operation,
            "deadline": timestamp.string(from: Date().addingTimeInterval(5)), "payload": body,
        ])
        let frame = try await peer.service.invoke(request)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: frame) as? [String: Any])
    }
}
