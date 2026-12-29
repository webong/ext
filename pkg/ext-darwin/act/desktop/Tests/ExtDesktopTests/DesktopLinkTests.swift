import Foundation
import XCTest
@testable import ExtDesktop

/// The link against a peer that answers from a script, as an untrusted VM would.
final class DesktopLinkTests: XCTestCase {
    private static let hello = #"{"id":"hello","payload":{"identity":{"id":"g","revision":"r"},"contracts":[{"name":"c","version":"v1","operations":[{"name":"go","surface":"action"}]}]}}"#

    /// Answers each line it reads with the next of `answers`, then falls silent.
    private func link(_ answers: [String], requests: Requests = Requests()) throws -> DesktopLink {
        var ends: [Int32] = [0, 0]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &ends), 0)
        let (ours, theirs) = (ends[0], ends[1])
        var on: Int32 = 1
        _ = setsockopt(theirs, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
        Thread.detachNewThread {
            let input = fdopen(theirs, "r+")!
            var line: UnsafeMutablePointer<CChar>?
            var size = 0
            var left = answers[...]
            while getline(&line, &size, input) > 0 {
                requests.append(String(cString: line!))
                guard let answer = left.popFirst() else { continue }
                _ = (answer + "\n").withCString { write(theirs, $0, strlen($0)) }
            }
            free(line)
            fclose(input)
        }
        return try DesktopLink(descriptor: ours, timeoutMS: 2_000) { close(ours) }
    }

    final class Requests {
        private let lock = NSLock()
        private var lines: [String] = []
        func append(_ line: String) { lock.withLock { lines.append(line) } }
        var last: [String: Any]? {
            lock.withLock { lines.last }.flatMap { try? JSONSerialization.jsonObject(with: Data($0.utf8)) as? [String: Any] }
        }
    }

    private func assertCode<T>(_ code: String, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) { XCTAssertEqual(($0 as? DesktopError)?.code, code, line: line) }
    }

    func testCallsAndRefusals() throws {
        let requests = Requests()
        let link = try link([Self.hello, #"{"id":"c1","payload":{"a":1}}"#, #"{"id":"c2","error":{"code":"stale","message":"gone"}}"#,
                             #"{"id":"c3","error":{"code":"operation_failed","message":"no"}}"#], requests: requests)
        XCTAssertEqual(try link.call(contract: "c", operation: "go", payload: ["timeout_ms": 30_000], timeoutMS: 5_000), Data(#"{"a":1}"#.utf8))
        let request = try XCTUnwrap(requests.last)
        XCTAssertEqual(request["surface"] as? String, "action")
        XCTAssertEqual((request["plugin"] as? [String: String])?["id"], "g")
        XCTAssertEqual((request["payload"] as? [String: Int])?["timeout_ms"], 4_500, "the guest must answer before the caller gives up")
        assertCode("stale") { try link.call(contract: "c", operation: "go", payload: [:], timeoutMS: 1_000) }
        assertCode("unavailable") { try link.call(contract: "c", operation: "go", payload: [:], timeoutMS: 1_000) }
        assertCode("unsupported") { try link.call(contract: "c", operation: "stop", payload: [:], timeoutMS: 1_000) }
        XCTAssertTrue(link.isOpen, "a refusal keeps the desktop")
    }

    func testALateOrWrongAnswerEndsTheLink() throws {
        let silent = try link([Self.hello])
        assertCode("timeout") { try silent.call(contract: "c", operation: "go", payload: [:], timeoutMS: 50) }
        XCTAssertFalse(silent.isOpen)
        assertCode("unavailable") { try silent.call(contract: "c", operation: "go", payload: [:], timeoutMS: 50) }

        for answer in [#"{"id":"c9","payload":{}}"#, "nonsense", #"{"id":"c1"}"#] {
            let wrong = try link([Self.hello, answer])
            assertCode("unavailable") { try wrong.call(contract: "c", operation: "go", payload: [:], timeoutMS: 1_000) }
            XCTAssertFalse(wrong.isOpen)
        }
        let endless = try link([Self.hello, String(repeating: "x", count: DesktopLink.maxFrameBytes + (1 << 20))])
        assertCode("limit") { try endless.call(contract: "c", operation: "go", payload: [:], timeoutMS: 20_000) }
        assertCode("unavailable") { try link([#"{"id":"hello","payload":{}}"#]) }
    }
}
