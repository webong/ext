import Foundation
import XCTest
@testable import ExtDesktop

/// The guest in a VM, played by a peer that answers from a script, as an untrusted VM would.
final class DesktopGuestTests: XCTestCase {
    private static let hello = #"{"apiVersion":"ext.io.pc/v1","id":"hello","payload":{"apiVersion":"ext.io.pc/v1","identity":{"id":"g","revision":"r"},"contracts":[{"name":"c","version":"v1","operations":[{"name":"go","surface":"action"}]}]}}"#

    /// Answers each line it reads with the next of `answers`, then falls silent.
    private func guest(_ answers: [String], requests: Requests = Requests()) throws -> DesktopGuest {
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
        return try DesktopGuest(socket: ours, timeoutMS: 2_000)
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
        let desktop = try guest([Self.hello, #"{"apiVersion":"ext.io.pc/v1","id":"1","payload":{"a":1}}"#, #"{"apiVersion":"ext.io.pc/v1","id":"2","error":{"code":"stale","message":"gone"}}"#,
                             #"{"apiVersion":"ext.io.pc/v1","id":"3","error":{"code":"operation_failed","message":"no"}}"#], requests: requests)
        XCTAssertEqual(try desktop.call(contract: "c", operation: "go", request: Data(#"{"timeout_ms":30000}"#.utf8), timeoutMS: 5_000), Data(#"{"a":1}"#.utf8))
        let request = try XCTUnwrap(requests.last)
        XCTAssertEqual(request["surface"] as? String, "action")
        XCTAssertEqual((request["plugin"] as? [String: String])?["id"], "g")
        XCTAssertEqual((request["payload"] as? [String: Int])?["timeout_ms"], 30_000)
        assertCode("stale") { try desktop.call(contract: "c", operation: "go", request: Data("{}".utf8), timeoutMS: 1_000) }
        assertCode("unavailable") { try desktop.call(contract: "c", operation: "go", request: Data("{}".utf8), timeoutMS: 1_000) }
        assertCode("unsupported") { try desktop.call(contract: "c", operation: "stop", request: Data("{}".utf8), timeoutMS: 1_000) }
        XCTAssertTrue(desktop.isOpen, "a refusal keeps the desktop")
    }

    func testALateOrWrongAnswerEndsTheDesktop() throws {
        let silent = try guest([Self.hello])
        assertCode("timeout") { try silent.call(contract: "c", operation: "go", request: Data("{}".utf8), timeoutMS: 50) }
        XCTAssertFalse(silent.isOpen)
        assertCode("unavailable") { try silent.call(contract: "c", operation: "go", request: Data("{}".utf8), timeoutMS: 50) }

        for answer in [#"{"apiVersion":"ext.io.pc/v1","id":"9","payload":{}}"#, "nonsense", #"{"apiVersion":"ext.io.pc/v1","id":"1"}"#] {
            let wrong = try guest([Self.hello, answer])
            assertCode("unavailable") { try wrong.call(contract: "c", operation: "go", request: Data("{}".utf8), timeoutMS: 1_000) }
            XCTAssertFalse(wrong.isOpen)
        }
        assertCode("unavailable") { try guest([#"{"apiVersion":"ext.io.pc/v1","id":"hello","payload":{}}"#]) }
    }
}
