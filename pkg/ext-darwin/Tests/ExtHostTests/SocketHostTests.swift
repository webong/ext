#if os(macOS)
import Foundation
import XCTest
@testable import ExtHost

/// The engine's own tests cover what a guest can do wrong; these cover what crosses into Swift.
final class SocketHostTests: XCTestCase {
    private static let descriptor = #"{"apiVersion":"ext.io.pc/v1","identity":{"id":"socket/test","revision":"r1"},"contracts":[{"name":"socket.test","version":"v1","operations":[{"name":"go"}]}]}"#
    private static let hello = #"{"apiVersion":"ext.io.pc/v1","id":"hello","payload":\#(descriptor)}"#

    /// A guest that answers each line it reads with the next of `answers`, then falls silent.
    private func guest(_ answers: [String]) -> Int32 {
        var ends: [Int32] = [0, 0]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &ends), 0)
        let theirs = ends[1]
        var on: Int32 = 1
        _ = setsockopt(theirs, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
        Thread.detachNewThread {
            let input = fdopen(theirs, "r+")!
            var line: UnsafeMutablePointer<CChar>?
            var size = 0
            var left = answers[...]
            while getline(&line, &size, input) > 0 {
                guard let answer = left.popFirst() else { continue }
                _ = (answer + "\n").withCString { write(theirs, $0, strlen($0)) }
            }
            free(line)
            fclose(input)
        }
        return ends[0]
    }

    func testCallsARefusalAndSilence() throws {
        var seen: [Data] = []
        let host = try SocketHost(socket: guest([
            Self.hello, #"{"apiVersion":"ext.io.pc/v1","id":"1","payload":{"a":1}}"#,
            #"{"apiVersion":"ext.io.pc/v1","id":"2","error":{"code":"stale","message":"gone"}}"#,
        ]), ownClock: true) { seen.append($0); return true }
        XCTAssertFalse(host.isReady)
        try host.start(timeoutMS: 5_000)
        XCTAssertEqual(seen, [Data(Self.descriptor.utf8)])
        XCTAssertTrue(host.isReady)
        XCTAssertEqual(try host.call(contract: "socket.test", version: "v1", operation: "go", timeoutMS: 5_000), Data(#"{"a":1}"#.utf8))
        assertError(.remote(code: "stale", message: "gone")) { try host.call(contract: "socket.test", version: "v1", operation: "go", timeoutMS: 5_000) }
        assertError(.engine("unsupported")) { try host.call(contract: "socket.test", version: "v1", operation: "stop", timeoutMS: 5_000) }
        assertError(.engine("timeout")) { try host.call(contract: "socket.test", version: "v1", operation: "go", timeoutMS: 50) }
        XCTAssertFalse(host.isReady)
    }

    func testRefusals() throws {
        let denied = try SocketHost(socket: guest([Self.hello])) { _ in false }
        assertError(.engine("denied")) { try denied.start(timeoutMS: 5_000) }
        let other = Self.descriptor.replacingOccurrences(of: "r1", with: "r2")
        let mismatched = try SocketHost(socket: guest([Self.hello]), descriptor: Data(other.utf8))
        assertError(.engine("mismatch")) { try mismatched.start(timeoutMS: 5_000) }
        assertError(.engine("invalid")) { try SocketHost(socket: -1) }
    }

    func testCloseEndsAWaitingCall() throws {
        let host = try SocketHost(socket: guest([Self.hello]))
        try host.start(timeoutMS: 5_000)
        DispatchQueue.global().asyncAfter(deadline: .now() + 0.1) { host.close() }
        assertError(.engine("closed")) { try host.call(contract: "socket.test", version: "v1", operation: "go", timeoutMS: 60_000) }
    }

    private func assertError<T>(_ expected: HostError, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) { XCTAssertEqual($0 as? HostError, expected, line: line) }
    }
}
#endif
