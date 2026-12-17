import ExtAudioPeer
import ExtPluginGuest
import Foundation
import XCTest

final class AudioPeerTests: XCTestCase {
    private let identity = Identity(id: "system.audio.fixture", revision: String(repeating: "b", count: 64))
    private let capture = AudioEndpoint(id: "capture", name: "Approved source", direction: .capture)
    private let playback = AudioEndpoint(id: "playback", name: "Approved sink", direction: .playback)

    func testSessionFixture() async throws {
        let fixture = try fixture()
        let sink = TestStream()
        let peer = try AudioPeer(identity: identity, endpoints: [capture, playback],
                                 grant: AudioGrant(playback: [playback.id]), authorize: { _ in }) { _, _, _ in sink }
        var session: String?
        for row in try XCTUnwrap(fixture["open_cases"] as? [[String: Any]]) {
            var args = row
            args["endpoint_id"] = playback.id
            let response = try await call(peer, "open_playback", args)
            XCTAssertEqual(code(response), row["code"] as? String, "\(row)")
            guard row["code"] == nil else { continue }
            let value = try payload(response)
            let format = try XCTUnwrap(value["format"] as? [String: Any])
            let expected = try XCTUnwrap(fixture["format"] as? [String: Any])
            XCTAssertEqual(format as NSDictionary, expected as NSDictionary)
            XCTAssertEqual(value["idle_timeout_ms"] as? Int, fixture["idle_timeout_ms"] as? Int)
            let id = try XCTUnwrap(value["session_id"] as? String)
            if row["max_duration_ms"] as? Int == 1 {
                try await Task.sleep(nanoseconds: 30_000_000)
            } else {
                session = id
            }
        }
        let maximumSession = try XCTUnwrap(session)
        _ = try await call(peer, "stop", ["session_id": maximumSession])
        let denied = try await call(peer, "open_capture", opening(capture.id))
        XCTAssertEqual(code(denied), "denied")

        let opened = try await call(peer, "open_playback", opening(playback.id))
        let id = try XCTUnwrap(try payload(opened)["session_id"] as? String)
        let wrongDirection = try await call(peer, "read", ["session_id": id])
        XCTAssertEqual(code(wrongDirection), "denied")
        for row in try XCTUnwrap(fixture["transfer_cases"] as? [[String: Any]]) {
            let response = try await call(peer, "write", ["session_id": id, "pcm_base64": row["pcm_base64"]!])
            XCTAssertEqual(code(response), row["code"] as? String, "\(row)")
        }
        XCTAssertEqual(sink.writes, [Data([0x34, 0x12, 0xdc, 0xcd])])
        await peer.close()
        XCTAssertTrue(sink.closed)
    }

    func testCaptureStopsOnIdleAndNativeEnd() async throws {
        let source = TestStream(sample: Data([1, 2, 3, 4]))
        let replacement = TestStream()
        let factory = StreamFactory([source, replacement])
        let peer = try AudioPeer(identity: identity, endpoints: [capture], grant: AudioGrant(capture: [capture.id]),
                                 authorize: { _ in }) { _, _, ended in factory.open(ended) }
        let opened = try await call(peer, "open_capture", opening(capture.id))
        let id = try XCTUnwrap(try payload(opened)["session_id"] as? String)
        let sample = try await call(peer, "read", ["session_id": id])
        XCTAssertEqual(try payload(sample)["pcm_base64"] as? String, "AQIDBA==")
        let pending = try await call(peer, "read", ["session_id": id])
        XCTAssertTrue(try payload(pending)["pcm_base64"] is NSNull)
        for _ in 0..<30 where !source.closed { try await Task.sleep(nanoseconds: 100_000_000) }
        XCTAssertTrue(source.closed)
        let expired = try await call(peer, "read", ["session_id": id])
        XCTAssertEqual(code(expired), "not_found")
        let next = try await call(peer, "open_capture", opening(capture.id))
        let nextID = try XCTUnwrap(try payload(next)["session_id"] as? String)
        factory.end()
        for _ in 0..<20 where !replacement.closed { try await Task.sleep(nanoseconds: 20_000_000) }
        XCTAssertTrue(replacement.closed)
        let ended = try await call(peer, "read", ["session_id": nextID])
        XCTAssertEqual(code(ended), "not_found")
        await peer.close()
    }

    func testOpenAfterExpiryWaitsForTheExpiredStreamToClose() async throws {
        let first = TestStream(closeDelay: 300_000_000)
        let second = TestStream()
        let factory = StreamFactory([first, second])
        let peer = try AudioPeer(identity: identity, endpoints: [playback], grant: AudioGrant(playback: [playback.id]),
                                 authorize: { _ in }) { _, _, ended in factory.open(ended) }
        var short = opening(playback.id)
        short["max_duration_ms"] = 100
        let opened = try await call(peer, "open_playback", short)
        let id = try XCTUnwrap(try payload(opened)["session_id"] as? String)
        try await Task.sleep(nanoseconds: 175_000_000)
        let expired = try await call(peer, "stop", ["session_id": id])
        XCTAssertEqual(code(expired), "not_found")
        let next = try await call(peer, "open_playback", opening(playback.id))
        XCTAssertNil(code(next), "\(next)")
        XCTAssertTrue(first.closed)
        await peer.close()
        XCTAssertTrue(second.closed)
    }

    private func call(_ peer: AudioPeer, _ operation: String, _ args: [String: Any]) async throws -> [String: Any] {
        let plugin = try JSONSerialization.jsonObject(with: JSONEncoder().encode(identity))
        let contract = try JSONSerialization.jsonObject(with: JSONEncoder().encode(AudioPeer.contract))
        let request = try JSONSerialization.data(withJSONObject: [
            "apiVersion": "ext.io.pc/v1", "id": UUID().uuidString, "plugin": plugin,
            "contract": contract, "operation": operation, "surface": operation == "list" ? "observation" : "action",
            "deadline": ISO8601DateFormatter().string(from: Date().addingTimeInterval(30)), "payload": args,
        ])
        let response = try await peer.service.invoke(request)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: response) as? [String: Any])
    }

    private func code(_ response: [String: Any]) -> String? {
        (response["error"] as? [String: Any])?["code"] as? String
    }

    private func payload(_ response: [String: Any]) throws -> [String: Any] {
        try XCTUnwrap(response["payload"] as? [String: Any], "\(response)")
    }

    private func opening(_ endpoint: String) -> [String: Any] {
        ["endpoint_id": endpoint, "max_packet_bytes": 4, "max_duration_ms": 10_000]
    }

    private func fixture() throws -> [String: Any] {
        var root = URL(fileURLWithPath: #filePath)
        for _ in 0..<5 { root.deleteLastPathComponent() }
        let data = try Data(contentsOf: root.appendingPathComponent("tests/fixtures/system/audio/v1/session.json"))
        return try XCTUnwrap(JSONSerialization.jsonObject(with: data) as? [String: Any])
    }
}

private final class TestStream: AudioStream, @unchecked Sendable {
    private let lock = NSLock()
    private var sample: Data?
    private var packets: [Data] = []
    private var stopped = false
    private let closeDelay: UInt64

    init(sample: Data? = nil, closeDelay: UInt64 = 0) {
        self.sample = sample
        self.closeDelay = closeDelay
    }

    var writes: [Data] { lock.withLock { packets } }
    var closed: Bool { lock.withLock { stopped } }
    func read() -> Data? { lock.withLock { defer { sample = nil }; return sample } }
    func write(_ pcm: Data) { lock.withLock { packets.append(pcm) } }
    func close() async {
        if closeDelay > 0 { try? await Task.sleep(nanoseconds: closeDelay) }
        lock.withLock { stopped = true }
    }
}

private final class StreamFactory: @unchecked Sendable {
    private let lock = NSLock()
    private var streams: [TestStream]
    private var ended: (@Sendable () -> Void)?

    init(_ streams: [TestStream]) { self.streams = streams }

    func open(_ ended: @escaping @Sendable () -> Void) -> TestStream {
        lock.withLock {
            self.ended = ended
            return streams.removeFirst()
        }
    }

    func end() { lock.withLock { ended }?() }
}
