#if os(macOS)
import CExtPledge
import Foundation

/// The host's side of one event stream (`ext.stream/v2`, docs/adr-event-streams.md). The engine holds
/// the position, checks that no item is missing, waits for the guest's signals and repeats what was lost.
/// Several threads may use it, such as one that reads and one that sends. The guest keeps the stream when
/// this goes; `close()` has it forget.
public final class HostEventStream: @unchecked Sendable {
    public struct Options: Sendable {
        /// The time each call to the guest has, at least 2 seconds.
        public var callTimeoutMS = 30_000
        /// How long a read waits for the guest's signal before it asks again.
        public var pollMS = 5_000
        public init() {}
    }

    /// Where to read on.
    public struct Position: Codable, Equatable, Sendable {
        public var id: String
        /// The last item kept. Store the last one stored rather than the last one read.
        public var after: UInt64
        /// The number of inputs sent.
        public var input: UInt64
        public init(id: String, after: UInt64, input: UInt64) {
            self.id = id
            self.after = after
            self.input = input
        }
    }

    public struct Item: Equatable, Sendable {
        public let seq: UInt64
        /// JSON text.
        public let value: Data
    }

    public enum State: Equatable, Sendable {
        case running, done, stopped
        /// The work's own error, which is untrusted text.
        case failed(code: String, message: String)
    }

    public struct Batch: Equatable, Sendable {
        public let items: [Item]
        /// Other than `running`, it comes with or after the last item, and again for every later read.
        public let state: State
    }

    private let host: SocketHost  // outlives the handle
    private let handle: UInt64

    fileprivate init(_ host: SocketHost, _ named: [String: Any], _ options: Options) throws {
        var config = named
        config["call_timeout_ms"] = options.callTimeoutMS
        config["poll_ms"] = options.pollMS
        let bytes = try JSONSerialization.data(withJSONObject: config)
        var opened: UInt64 = 0
        try SocketHost.check(bytes.withUnsafeBytes {
            ext_pledge_host_open_stream(host.host, $0.bindMemory(to: CChar.self).baseAddress, $0.count, &opened)
        })
        self.host = host
        handle = opened
        if let refused = try call("start")["error"] as? [String: Any] {
            throw HostError.remote(code: refused["code"] as? String ?? "", message: refused["message"] as? String ?? "")
        }
    }

    // Every call holds this object, so none is in flight here.
    deinit { _ = ext_pledge_close(handle) }

    /// Waits up to `timeoutMS` for items after the last ones read. After any failure the same read gets the
    /// same items. `HostError.engine("not_found")`: the stream did not survive.
    public func read(timeoutMS: Int = 30_000, limit: Int = 256) throws -> Batch {
        let answer = try call("read", ["timeout_ms": timeoutMS, "limit": limit])
        guard let items = answer["items"] as? [[String: Any]], let name = answer["state"] as? String else {
            throw HostError.engine("protocol")
        }
        let state: State
        switch name {
        case "running": state = .running
        case "done": state = .done
        case "stopped": state = .stopped
        default:
            let error = answer["error"] as? [String: Any]
            state = .failed(code: error?["code"] as? String ?? "", message: error?["message"] as? String ?? "")
        }
        return Batch(items: try items.map { item in
            Item(seq: (item["seq"] as? NSNumber)?.uint64Value ?? 0,
                 value: try JSONSerialization.data(withJSONObject: item["value"] ?? NSNull(), options: .fragmentsAllowed))
        }, state: state)
    }

    /// Says that every item up to `seq` is stored, so the guest may forget them. A guest that keeps as many
    /// as it may produces no more until then.
    public func acknowledge(_ seq: UInt64) throws { _ = try call("ack", ["seq": seq]) }

    /// Sends the work one value, as JSON text. `capacity`: its queue is full. `sequence`: it has ended.
    public func send(_ value: Data) throws {
        guard let value = try? JSONSerialization.jsonObject(with: value, options: .fragmentsAllowed) else {
            throw HostError.engine("invalid")
        }
        _ = try call("send", ["value": value])
    }

    /// Asks the work to end. What it still produces is read as before.
    public func stop() throws { _ = try call("stop") }

    /// Has the guest forget the stream, stopping its work if it runs.
    public func close() throws { _ = try call("close") }

    /// What `SocketHost.resumeStream(at:options:)` takes to read on, in this session or a later one.
    public func position() throws -> Position {
        let answer = try call("position")
        guard let id = answer["id"] as? String, let after = answer["after"] as? NSNumber, let input = answer["input"] as? NSNumber else {
            throw HostError.engine("protocol")
        }
        return Position(id: id, after: after.uint64Value, input: input.uint64Value)
    }

    private func call(_ operation: String, _ input: [String: Any] = [:]) throws -> [String: Any] {
        let bytes = try JSONSerialization.data(withJSONObject: input)
        var out: UnsafeMutablePointer<CChar>?
        var length = 0
        let status = bytes.withUnsafeBytes {
            ext_pledge_call(handle, operation, $0.bindMemory(to: CChar.self).baseAddress, $0.count, &out, &length)
        }
        defer { ext_pledge_free(out) }
        try SocketHost.check(status)
        guard let out, length > 0 else { return [:] }
        let answer = try JSONSerialization.jsonObject(with: Data(bytes: out, count: length), options: .fragmentsAllowed)
        return answer as? [String: Any] ?? [:]
    }
}

extension SocketHost {
    /// Opens an event stream of the started guest with `parameters`, any JSON value as text.
    /// `HostError.engine("unsupported")`: the guest has none. `HostError.remote`: the guest refused.
    public func openStream(parameters: Data = Data("{}".utf8), options: HostEventStream.Options = .init()) throws -> HostEventStream {
        guard let value = try? JSONSerialization.jsonObject(with: parameters, options: .fragmentsAllowed) else {
            throw HostError.engine("invalid")
        }
        return try HostEventStream(self, ["parameters": value], options)
    }

    /// Reads on in a stream opened before, on this session or an earlier one if the stream outlives it.
    public func resumeStream(at position: HostEventStream.Position, options: HostEventStream.Options = .init()) throws -> HostEventStream {
        try HostEventStream(self, ["id": position.id, "after": position.after, "input": position.input], options)
    }
}
#endif
