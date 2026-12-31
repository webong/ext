#if os(macOS)
import ExtGuest
import Foundation
import XCTest
@testable import ExtHost

/// The engine's stream over the SDK's own guest, at the two ends of a socket.
final class HostEventStreamTests: XCTestCase {
    private struct Parameters: Codable {
        var count = 0
        var echo = false
        var fail: String?
        var refuse: String?
    }

    // A read waits for the guest's signal: the timer is too far off to stand in for one.
    private let options: HostEventStream.Options = {
        var options = HostEventStream.Options()
        options.pollMS = 60_000
        return options
    }()

    private func started() throws -> SocketHost {
        let streams = try EventStreams { _, parameters in
            let p = try JSONDecoder().decode(Parameters.self, from: parameters)
            if let code = p.refuse { throw RemoteError(code: code, message: "not today") }
            return { stream in
                for n in 0..<p.count { try stream.write(n + 1) }
                while p.echo { try stream.write(json: try stream.input()) }
                if let code = p.fail { throw RemoteError(code: code, message: "told to") }
            }
        }
        let guest = try Guest(descriptor: Descriptor(
            identity: Identity(id: "swift/streams", revision: "r1"), contracts: [EventStreams.contract], reverse: [EventStreams.signal])
        ) { try streams.handle($0) }
        var ends: [Int32] = [0, 0]
        XCTAssertEqual(socketpair(AF_UNIX, SOCK_STREAM, 0, &ends), 0)
        let theirs = ends[1]
        var on: Int32 = 1
        _ = setsockopt(theirs, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
        Thread.detachNewThread {
            try? JSONLine.serve(guest, input: theirs, output: theirs)
            close(theirs)
        }
        let host = try SocketHost(socket: ends[0])
        try host.start(timeoutMS: 5_000)
        return host
    }

    private func open(_ host: SocketHost, _ parameters: Parameters) throws -> HostEventStream {
        try host.openStream(parameters: JSONEncoder().encode(parameters), options: options)
    }

    func testWhatTheGuestSaysWhenItRefuses() throws {
        let host = try started()
        XCTAssertThrowsError(try open(host, Parameters(refuse: "example/not_started"))) {
            XCTAssertEqual($0 as? HostError, .remote(code: "example/not_started", message: "not today"))
        }
        XCTAssertEqual(try open(host, Parameters(count: 1)).read().items.count, 1)
    }

    func testAStreamIsReadToItsEnd() throws {
        let stream = try open(try started(), Parameters(count: 5000))  // which holds the host
        var seen: UInt64 = 0
        while true {
            let batch = try stream.read()
            for item in batch.items {
                seen += 1
                XCTAssertEqual(item, HostEventStream.Item(seq: seen, value: Data(String(seen).utf8)))
            }
            try stream.acknowledge(seen)
            if batch.state != .running {
                XCTAssertEqual(batch.state, .done)
                break
            }
        }
        XCTAssertEqual(seen, 5000)
        try stream.close()
    }

    func testAHostSendsWhileItReadsAndStops() throws {
        let stream = try open(try started(), Parameters(echo: true))
        XCTAssertEqual(try stream.read(timeoutMS: 50), HostEventStream.Batch(items: [], state: .running))
        let sent = expectation(description: "sent")
        Thread.detachNewThread {
            do { for n in 1...50 { try stream.send(Data(#"{"n":\#(n)}"#.utf8)) } } catch { XCTFail("\(error)") }
            sent.fulfill()
        }
        var items: [HostEventStream.Item] = []
        while items.count < 50 { items += try stream.read().items }
        wait(for: [sent], timeout: 10)
        XCTAssertEqual(items, (1...50).map { HostEventStream.Item(seq: $0, value: Data(#"{"n":\#($0)}"#.utf8)) })
        try stream.stop()
        XCTAssertEqual(try stream.read(), HostEventStream.Batch(items: [], state: .stopped))
        assertError("sequence") { try stream.send(Data("1".utf8)) }
        assertError("invalid") { try stream.send(Data("{".utf8)) }
    }

    func testAStreamIsReadOnByItsID() throws {
        let host = try started()
        var first: HostEventStream? = try open(host, Parameters(count: 3, fail: "exit_1"))
        XCTAssertEqual(try first?.read(limit: 1).items.count, 1)
        let position = try XCTUnwrap(first?.position())
        XCTAssertEqual(position.after, 1)
        first = nil  // only here: the guest keeps the stream
        let again = try host.resumeStream(at: position, options: options)
        var seqs: [UInt64] = []
        var state = HostEventStream.State.running
        while state == .running {
            let batch = try again.read()
            seqs += batch.items.map(\.seq)
            state = batch.state
        }
        XCTAssertEqual(seqs, [2, 3])
        XCTAssertEqual(state, .failed(code: "exit_1", message: "told to"))
        try again.close()
        assertError("not_found") { try host.resumeStream(at: position, options: self.options).read() }
    }

    func testAWaitingReadEndsWithTheSession() throws {
        let host = try started()
        let stream = try open(host, Parameters(echo: true))
        DispatchQueue.global().asyncAfter(deadline: .now() + 0.1) { host.close() }
        assertError("closed") { try stream.read(timeoutMS: 20_000) }
    }

    private func assertError<T>(_ name: String, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) { XCTAssertEqual($0 as? HostError, .engine(name), line: line) }
    }
}
#endif
