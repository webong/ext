#if os(macOS)
import CExtEngine
import Foundation

/// A failure of a described peer operation. A worker's terminal error is
/// reported in its status, using the same native code names.
public struct LivePeerError: Error, Sendable {
    public let code: String
    public let message: String

    init(_ code: String, _ message: String) {
        self.code = code
        self.message = message
    }

    fileprivate init(_ status: ext_pledge_status, operation: String) {
        let name = String(cString: ext_pledge_code_name(status))
        self.init(name, "peer \(operation) failed (\(name))")
    }
}

/// Low-level binding of the C engine's described peer object. Use PeerHost
/// for automatic ledger forwarding, event handling and typed sessions.
/// A directory or client object runs one exchange. Create independent
/// objects for concurrent operations.
public final class LivePeer: @unchecked Sendable {
    private let lock = NSLock()
    private var handle: UInt64

    /// Pass a server, client or directory configuration. The directory of live peers
    /// is the caller's: answer each `peer_directory` event with the operation's result.
    public init(configuration: [String: Any]) throws {
        var config = configuration
        config["object"] = "peer"
        let data = try Self.encode(config)
        var opened: UInt64 = 0
        let status = data.withUnsafeBytes { bytes in
            ext_pledge_open(bytes.bindMemory(to: CChar.self).baseAddress, bytes.count, &opened)
        }
        guard status == EXT_PLEDGE_OK else { throw LivePeerError(status, operation: "open") }
        handle = opened
    }

    deinit { close() }

    public func start(_ input: [String: Any] = [:]) throws {
        _ = try call("start", Self.encode(input))
    }

    public func status() throws -> [String: Any] {
        try Self.decode(call("status"))
    }

    /// Wait for at most the requested number of milliseconds on this thread.
    public func events(timeoutMilliseconds: Int = 0, max: Int = 16) throws -> [[String: Any]] {
        try Self.decode(call("events", Self.encode(["timeout_ms": timeoutMilliseconds, "max": max])))
    }

    /// Supply a ticket and exactly one of payload or error. Approve review
    /// and renewal events with an NSNull payload.
    public func answer(_ input: [String: Any]) throws {
        guard input["ticket"] != nil, input["allow"] == nil,
              (input["payload"] != nil) != (input["error"] != nil) else {
            throw LivePeerError("invalid", "a peer answer needs a ticket and one payload or error")
        }
        _ = try call("answer", Self.encode(input))
    }

    /// Begin orderly shutdown. Continue draining events until closed.
    public func stop() throws { _ = try call("stop") }

    /// Release the native handle once. Closing a live server without first
    /// draining its shutdown can leave a lease to expire.
    public func close() {
        lock.lock()
        let current = handle
        handle = 0
        lock.unlock()
        if current != 0 { ext_pledge_close(current) }
    }

    // C holds an in-flight reference during each operation. Keep the Swift
    // lock out of blocking polls so answers and shutdown can proceed.
    func call(_ op: String, _ input: Data = Data()) throws -> Data {
        lock.lock()
        let current = handle
        lock.unlock()
        guard current != 0 else { throw LivePeerError("closed", "peer already closed") }
        return try Self.invoke(current, op, input)
    }

    static func invoke(_ current: UInt64, _ op: String, _ input: Data) throws -> Data {
        var output: UnsafeMutablePointer<CChar>?
        var size = 0
        let status = input.withUnsafeBytes { bytes in
            ext_pledge_call(current, op, bytes.bindMemory(to: CChar.self).baseAddress, bytes.count, &output, &size)
        }
        defer { ext_pledge_free(output) }
        guard status == EXT_PLEDGE_OK else { throw LivePeerError(status, operation: op) }
        guard let output else { throw LivePeerError("invalid", "peer returned no JSON") }
        return Data(bytes: output, count: size)
    }

    static func encode(_ object: [String: Any]) throws -> Data {
        guard JSONSerialization.isValidJSONObject(object) else {
            throw LivePeerError("invalid", "expected a JSON object")
        }
        return try JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
    }

    static func decode<T>(_ data: Data) throws -> T {
        guard let value = try JSONSerialization.jsonObject(with: data) as? T else {
            throw LivePeerError("invalid", "unexpected peer response")
        }
        return value
    }
}
#endif
