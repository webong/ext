@testable import ExtGuest
import Foundation
import XCTest

/// The shared cases every implementation of `ext.stream/v2` runs (lib/pledge/testdata/v1/stream-cases.json),
/// then what they leave to the binding, over a connection served on pipes.
final class EventStreamsTests: XCTestCase {
    private struct Refused: Error, Equatable { let code: String }

    /// A value threads share.
    private final class Shared<Value>: @unchecked Sendable {
        private let lock = NSLock()
        private var stored: Value
        init(_ value: Value) { stored = value }
        @discardableResult
        func use<T>(_ body: (inout Value) -> T) -> T {
            lock.lock()
            defer { lock.unlock() }
            return body(&stored)
        }
        var value: Value { use { $0 } }
    }

    /// The host's end of one served connection.
    private final class Host {
        let streams: EventStreams
        let scope = Shared("host")
        var signals = 0
        private var toGuest: Int32 = -1
        private let reader: FrameReader
        private let fromGuest: Int32
        private let served = DispatchSemaphore(value: 0)
        private let outcome = Shared<Error?>(nil)
        private var hungUp = false

        init(_ options: EventStreams.Options = .init(), open: @escaping @Sendable (Call, Data) throws -> EventStreams.Work) throws {
            var options = options
            options.scope = { [scope] _ in scope.value }
            streams = try EventStreams(options: options, open: open)
            let descriptor = Descriptor(
                identity: Identity(id: "swift/streams", revision: "r1"), contracts: [EventStreams.contract], reverse: [EventStreams.signal])
            let guest = try Guest(descriptor: descriptor) { [streams] in try streams.handle($0) }
            var down: [Int32] = [0, 0], up: [Int32] = [0, 0]
            XCTAssertEqual(pipe(&down), 0)
            XCTAssertEqual(pipe(&up), 0)
            toGuest = down[1]
            fromGuest = up[0]
            reader = FrameReader(descriptor: fromGuest)
            let (input, output) = (down[0], up[1])
            Thread { [served, outcome] in
                do { try JSONLine.serve(guest, input: input, output: output) } catch { outcome.use { $0 = error } }
                close(output)
                served.signal()
            }.start()
            try send(["id": .string("hello"), "operation": .string("session.hello")])
            let hello = try receive()
            XCTAssertEqual(
                hello["payload"]?.object?["reverse"],
                try JSONValue.parse(Array(#"[{"name":"ext.stream.signal","version":"v2","operations":[{"name":"ready"}]}]"#.utf8)))
        }

        deinit {
            hangUp()
            close(fromGuest)
        }

        func hangUp() {
            if hungUp { return }
            hungUp = true
            close(toGuest)
            XCTAssertEqual(served.wait(timeout: .now() + 10), .success)
            XCTAssertNil(outcome.value)
        }

        private func send(_ frame: [String: JSONValue]) throws {
            var frame = frame
            frame["apiVersion"] = .string("ext.io.pc/v1")
            if frame["frame"] == nil { frame["deadline"] = .string("2099-01-01T00:00:00Z") }
            let bytes = Array((text(.object(frame)) + "\n").utf8)
            var offset = 0
            while offset < bytes.count {
                let n = bytes.withUnsafeBytes { sysWrite(toGuest, $0.baseAddress! + offset, $0.count - offset) }
                guard n > 0 else { throw Refused(code: "write") }
                offset += n
            }
        }

        private func receive() throws -> [String: JSONValue] {
            try XCTUnwrap(JSONValue.parse(XCTUnwrap(reader.next())).object)
        }

        func call(_ operation: String, _ payload: JSONValue) throws -> JSONValue {
            try send([
                "id": .string("1"), "plugin": .object(["id": .string("swift/streams"), "revision": .string("r1")]),
                "contract": .object(["name": .string("ext.stream"), "version": .string("v2")]),
                "operation": .string(operation), "payload": payload,
            ])
            while true {
                let frame = try receive()
                if frame["frame"] != nil {
                    XCTAssertEqual(frame["operation"], .string("ready"))
                    XCTAssertNil(frame["parent"])
                    signals += 1
                    try send(["frame": .string("reverse_response"), "id": XCTUnwrap(frame["id"]), "payload": .object([:])])
                } else if let error = frame["error"]?.object {
                    throw Refused(code: error["code"]?.string ?? "")
                } else {
                    return try XCTUnwrap(frame["payload"])
                }
            }
        }

        func open(_ parameters: String) throws -> String {
            let answer = try call("open", .object(["parameters": JSONValue.parse(Array(parameters.utf8))]))
            return try XCTUnwrap(answer.object?["id"]?.string)
        }

        func on(_ id: String, _ operation: String, _ more: [String: JSONValue] = [:]) throws {
            _ = try call(operation, .object(more.merging(["id": .string(id)]) { $1 }))
        }

        func read(_ id: String, after: Int) throws -> [String: JSONValue] {
            let at = JSONValue.number(String(after))
            let answer = try call("read", .object([
                "id": .string(id), "after": at, "ack": at, "limit": .number("256"), "wait_ms": .number("1000"),
            ]))
            return try XCTUnwrap(answer.object)
        }

        /// Reads until something is new or the stream has ended: the values, the state and the error.
        func next(_ id: String, after: Int) throws -> (values: [String], state: String, error: JSONValue?) {
            while true {
                let batch = try read(id, after: after)
                guard case .array(let items)? = batch["items"], let state = batch["state"]?.string else { throw Refused(code: "batch") }
                if items.isEmpty, state == "running" { continue }
                return (items.map { text($0.object?["value"] ?? .null) }, state, batch["error"])
            }
        }

        /// The signals since the last look: a call's answer comes after every frame written before it.
        func ready() throws -> Int {
            try on("no-such-stream", "close")
            defer { signals = 0 }
            return signals
        }
    }

    private static func failure(_ code: String, _ message: String) -> JSONValue {
        .object(["code": .string(code), "message": .string(message)])
    }

    private func assertRefused<T>(_ code: String, _ at: String = "", line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), at, line: line) { XCTAssertEqual($0 as? Refused, Refused(code: code), at, line: line) }
    }

    /// Work a test drives: its stream, and how it ends.
    private final class Driven: @unchecked Sendable {
        let stream: EventStream
        let end = DispatchSemaphore(value: 0)
        var error: RemoteError?
        init(_ stream: EventStream) { self.stream = stream }
        func finish() {
            end.signal()
            while !stream.isFinished { usleep(500) }
        }
    }

    func testTheSharedCases() throws {
        var url = URL(fileURLWithPath: #filePath)
        for _ in 0..<5 { url.deleteLastPathComponent() }
        url.appendPathComponent("lib/pledge/testdata/v1")
        if let path = ProcessInfo.processInfo.environment["EXT_FIXTURES"] { url = URL(fileURLWithPath: path) }
        let root = try JSONValue.parse(Array(Data(contentsOf: url.appendingPathComponent("stream-cases.json"))))
        guard case .array(let cases)? = root.object?["cases"] else { return XCTFail("no cases") }
        XCTAssertGreaterThanOrEqual(cases.count, 28)
        for entry in cases { try run(XCTUnwrap(entry.object)) }
    }

    private func run(_ entry: [String: JSONValue]) throws {
        let given = entry["options"]?.object ?? [:]
        func bound(_ name: String, _ absent: Int) -> Int {
            if case .number(let text)? = given[name] { return Int(text)! }
            return absent
        }
        var options = EventStreams.Options()
        options.capacity = bound("capacity", 8)
        options.maxItems = bound("max_items", options.maxItems)
        options.maxInputs = bound("max_inputs", options.maxInputs)
        options.maxBytes = bound("max_bytes", options.maxBytes)
        options.lifetime = try XCTUnwrap(.init(rawValue: given["lifetime"]?.string ?? "session"))
        let started = Shared<[Driven]>([])
        let host = try Host(options) { _, _ in
            return { stream in
                let driven = Driven(stream)
                started.use { $0.append(driven) }
                driven.end.wait()
                if let error = driven.error { throw error }
            }
        }
        defer {
            for driven in started.value { driven.end.signal() }
            XCTAssertTrue(host.streams.close(timeout: 10))
        }
        var ids: [String: JSONValue] = [:]
        var named: [String: Driven] = [:]
        guard case .array(let steps)? = entry["steps"] else { return XCTFail("no steps") }
        for (index, value) in steps.enumerated() {
            let step = try XCTUnwrap(value.object)
            let at = "\(entry["name"]?.string ?? "?"), step \(index)"
            let driven = named[step["stream"]?.string ?? ""]
            if let operation = step["call"]?.string {
                var payload = try XCTUnwrap(step["payload"])
                if var members = payload.object, let id = members["id"]?.string, let real = ids[id] {
                    members["id"] = real
                    payload = .object(members)
                }
                host.scope.use { $0 = step["scope"]?.string ?? "host" }
                defer { host.scope.use { $0 = "host" } }
                if let code = step["error"]?.string {
                    assertRefused(code, at) { try host.call(operation, payload) }
                    continue
                }
                var answer = try host.call(operation, payload)
                if operation == "open", var members = answer.object {
                    let name = step["as"]?.string
                    ids["$" + (name ?? "id")] = members.removeValue(forKey: "id")
                    answer = .object(members)
                    let count = named.count + 1
                    while started.use({ $0.count }) < count { usleep(500) }
                    named[name ?? ""] = started.value[count - 1]
                }
                XCTAssertEqual(answer, step["response"], at)
            } else if let value = step["write"] {
                var refused: EventStreamError?
                do { try driven!.stream.write(json: Data(text(value).utf8), timeout: 0) } catch { refused = error as? EventStreamError ?? .invalid }
                XCTAssertEqual(refused, step["full"] == .bool(true) ? .full : step["closed"] == .bool(true) ? .closed : nil, at)
            } else if let error = step["finish"] {
                if let error = error.object { driven!.error = RemoteError(code: error["code"]!.string!, message: error["message"]!.string!) }
                driven!.finish()
            } else if let value = step["input"] {
                XCTAssertEqual(try JSONValue.parse(Array(driven!.stream.input(timeout: 0))), value, at)
            } else if step["input_empty"] != nil {
                XCTAssertThrowsError(try driven!.stream.input(timeout: 0), at) { XCTAssertEqual($0 as? EventStreamError, .empty, at) }
            } else if let stopping = step["stopping"] {
                XCTAssertEqual(.bool(driven!.stream.isStopping), stopping, at)
            } else if case .number(let count)? = step["ready"] {
                XCTAssertEqual(try host.ready(), Int(count), at)
            } else {
                XCTFail("an unknown step: \(at)")
            }
        }
    }

    func testAWriterWaitsForTheHost() throws {
        let written = Shared(0)
        var options = EventStreams.Options()
        options.maxItems = 10
        let host = try Host(options) { _, parameters in
            guard let count = try? JSONDecoder().decode(Int.self, from: parameters) else {
                throw RemoteError(code: "no_count", message: "a count is needed")
            }
            return { stream in
                for n in 1...count {
                    try stream.write(n)
                    written.use { $0 = n }
                }
            }
        }
        assertRefused("no_count") { try host.open("null") }
        let id = try host.open("2000")
        var seen = 0
        while true {
            let batch = try host.next(id, after: seen)
            XCTAssertEqual(batch.values, batch.values.indices.map { String(seen + 1 + $0) })
            seen += batch.values.count
            XCTAssertLessThanOrEqual(written.value, seen + 10)
            if batch.state != "running" {
                XCTAssertEqual(batch.state, "done")
                break
            }
        }
        XCTAssertEqual(seen, 2000)
    }

    func testInputAStopAndAClose() throws {
        let log = Shared<[String]>([])
        let ended = DispatchSemaphore(value: 0)
        let host = try Host { _, _ in
            return { stream in
                defer { ended.signal() }
                let asked = DispatchSemaphore(value: 0)
                stream.onStop {
                    log.use { $0.append("asked") }
                    asked.signal()
                }
                // A hook is dropped when the work returns first, so the work waits for its own.
                defer { _ = asked.wait(timeout: .now() + 10) }
                do {
                    while true { try stream.write(json: try stream.input()) }
                } catch EventStreamError.stopped {
                    try stream.write("bye")
                    throw EventStreamError.stopped
                } catch {
                    log.use { $0.append("\(error)") }
                    throw error
                }
            }
        }
        let id = try host.open("null")
        try host.on(id, "send", ["input": .number("1"), "value": .string("x")])
        XCTAssertEqual(try host.next(id, after: 0).values, ["\"x\""])
        try host.on(id, "stop")
        XCTAssertEqual(try host.next(id, after: 1).values, ["\"bye\""])
        XCTAssertEqual(try host.next(id, after: 2).state, "stopped")
        XCTAssertEqual(log.value, ["asked"])
        ended.wait()

        let other = try host.open("null")
        try host.on(other, "send", ["input": .number("1"), "value": .number("1")])
        _ = try host.next(other, after: 0)  // the work has set its hook
        try host.on(other, "close")
        assertRefused("not_found") { try host.read(other, after: 0) }
        XCTAssertEqual(ended.wait(timeout: .now() + 10), .success)
        XCTAssertEqual(log.value.sorted(), ["asked", "asked", "closed"])  // on two threads, in either order
    }

    func testWhatTheHostSeesOfAFailure() throws {
        struct Secret: Error {}
        let host = try Host { _, how in
            let how = try JSONDecoder().decode(String.self, from: how)
            return { _ in
                switch how {
                case "said": throw RemoteError(code: "exit_1", message: "it \"ended\"")
                case "code": throw RemoteError(code: "", message: "x")
                case "long": throw RemoteError(code: String(repeating: "c", count: 200), message: "x")
                case "cut": throw RemoteError(code: "cut", message: "a\u{0}b")
                default: throw Secret()
                }
            }
        }
        for how in ["said", "code", "long", "cut", "private"] {
            let end = try host.next(try host.open("\"\(how)\""), after: 0)
            XCTAssertEqual(end.state, "failed")
            XCTAssertEqual(end.error, how == "said" ? Self.failure("exit_1", "it \"ended\"") : Self.failure("failed", "the stream's work failed"), how)
        }
    }

    func testValues() throws {
        let ok = Shared(false)
        func nested(_ levels: Int) -> Data {
            Data((String(repeating: "[", count: levels) + "1" + String(repeating: "]", count: levels)).utf8)
        }
        let (deep, deeper) = (nested(60), nested(61))
        let host = try Host { _, _ in
            return { stream in
                let bad = [deeper, Data(), Data("{".utf8), Data("1 2".utf8), Data([0x22, 0xFF, 0x22])]
                ok.use { $0 = bad.allSatisfy { value in
                    do { try stream.write(json: value) } catch { return error as? EventStreamError == .invalid }
                    return false
                } }
                try stream.write(json: deep)
                try stream.write(["é": 1])
                try stream.write(json: Data("12345678901234567890.5".utf8))
            }
        }
        let id = try host.open("null")
        var values: [String] = []
        while true {
            let batch = try host.next(id, after: values.count)
            values += batch.values
            if batch.state != "running" { break }
        }
        XCTAssertTrue(ok.value)
        XCTAssertEqual(values, [String(decoding: deep, as: UTF8.self), "{\"é\":1}", "12345678901234567890.5"])
    }

    /// Other threads that wait in the stream, or keep it, when its work returns.
    func testAStreamOutlivesItsWorkSafely() throws {
        let kept = Shared<EventStream?>(nil)
        let waited = Shared<Error?>(nil)
        let out = DispatchSemaphore(value: 0)
        let host = try Host { _, _ in
            return { stream in
                kept.use { $0 = stream }
                let waiting = DispatchSemaphore(value: 0)
                Thread {
                    waiting.signal()
                    do { _ = try stream.input() } catch { waited.use { $0 = error } }
                    out.signal()
                }.start()
                waiting.wait()
                usleep(20_000)
            }
        }
        let id = try host.open("null")
        XCTAssertEqual(try host.next(id, after: 0).state, "done")
        XCTAssertEqual(out.wait(timeout: .now() + 5), .success)
        XCTAssertEqual(waited.value as? EventStreamError, .closed)
        try host.on(id, "close")
        let stream = try XCTUnwrap(kept.value)
        XCTAssertThrowsError(try stream.write(1)) { XCTAssertEqual($0 as? EventStreamError, .closed) }
        XCTAssertFalse(stream.isStopping)
        stream.onStop { XCTFail("the work has returned") }
    }

    func testStreamsGoOnWhenTheConnectionHasEnded() throws {
        let started = Shared<Driven?>(nil)
        let host = try Host { _, _ in
            return { stream in
                let driven = Driven(stream)
                started.use { $0 = driven }
                driven.end.wait()
            }
        }
        _ = try host.open("null")
        while started.value == nil { usleep(500) }
        let driven = try XCTUnwrap(started.value)
        host.hangUp()
        try driven.stream.write(1)  // its signal has nowhere to go
        XCTAssertFalse(host.streams.close(timeout: 0.01))
        XCTAssertTrue(driven.stream.isStopping)
        XCTAssertThrowsError(try driven.stream.write(2)) { XCTAssertEqual($0 as? EventStreamError, .closed) }
        driven.finish()
        XCTAssertTrue(host.streams.close(timeout: 10))
    }

    func testBoundsOutOfRangeAreRefused() {
        let changes: [(inout EventStreams.Options) -> Void] = [
            { $0.capacity = 0 }, { $0.capacity = 1025 }, { $0.maxItems = 0 }, { $0.maxInputs = -1 }, { $0.maxBytes = 1 << 19 },
        ]
        for change in changes {
            var options = EventStreams.Options()
            change(&options)
            XCTAssertThrowsError(try EventStreams(options: options) { _, _ in { _ in } })
        }
    }

    func testWithoutAConnectionTheHostWaitsInTheGuest() throws {
        let streams = try EventStreams { _, _ in { try $0.write("here") } }
        let guest = try Guest(descriptor: Descriptor(
            identity: Identity(id: "swift/streams", revision: "r1"), contracts: [EventStreams.contract], reverse: [EventStreams.signal])
        ) { try streams.handle($0) }
        func call(_ operation: String, _ payload: String) throws -> [String: JSONValue] {
            let request = #"{"apiVersion":"ext.io.pc/v1","id":"1","plugin":{"id":"swift/streams","revision":"r1"},"contract":{"name":"ext.stream","version":"v2"},"operation":"\#(operation)","payload":\#(payload),"deadline":"2099-01-01T00:00:00Z"}"#
            return try XCTUnwrap(JSONValue.parse(Array(guest.invoke(Data(request.utf8)))).object?["payload"]?.object)
        }
        let id = try XCTUnwrap(call("open", #"{"parameters":null}"#)["id"]?.string)
        let batch = try call("read", #"{"id":"\#(id)","limit":1,"wait_ms":1000}"#)
        XCTAssertEqual(batch["items"], .array([.object(["seq": .number("1"), "value": .string("here")])]))
    }
}

private func text(_ value: JSONValue) -> String {
    switch value {
    case .null: return "null"
    case .bool(let flag): return flag ? "true" : "false"
    case .number(let text): return text
    case .string(let text): return JSONValue.quote(text)
    case .array(let items): return "[" + items.map(text).joined(separator: ",") + "]"
    case .object(let members):
        return "{" + members.sorted { $0.key < $1.key }.map { JSONValue.quote($0.key) + ":" + text($0.value) }.joined(separator: ",") + "}"
    }
}
