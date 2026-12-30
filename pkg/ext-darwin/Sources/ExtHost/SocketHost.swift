// The engine that iOS apps link has no host.
#if os(macOS)
import CExtPledge
import Foundation

/// Why a host did not get an answer from its guest.
public enum HostError: Error, Equatable {
    /// The engine's status, by the name it gives it (`timeout`, `closed`, `protocol`, ...).
    case engine(String)
    /// The guest answered with an error of its own: its code and message, which are untrusted text.
    case remote(code: String, message: String)
}

/// A session with a guest at the other end of a socket the app connected, such as one in a virtual
/// machine: the engine's host (`EXT_PLEDGE_BACKEND_JSONLINE_SOCKET` in `ext_pledge_host.h`). The
/// engine checks the handshake, every request and every answer, and bounds them. Calls may come from
/// several threads and run one at a time. A call that runs out of time ends the session.
public final class SocketHost {
    private let host: OpaquePointer
    private let policy: Policy

    private final class Policy {
        let verify: (Data) -> Bool
        init(_ verify: @escaping (Data) -> Bool) { self.verify = verify }
    }

    /// Takes over `socket`, a connected stream socket, which stays the caller's if this throws.
    ///
    /// - Parameters:
    ///   - descriptor: What the guest must be, as JSON. Without one the guest's own is taken.
    ///   - ownClock: The guest's clock is not this machine's, so deadlines say nothing to it.
    ///   - verify: Decides on the descriptor the guest is held to, before any call. It must return
    ///     promptly and not use this host.
    public init(socket: Int32, descriptor: Data? = nil, ownClock: Bool = false,
                verify: @escaping (Data) -> Bool = { _ in true }) throws {
        policy = Policy(verify)
        var over = ext_pledge_jsonline_socket_options(
            struct_size: UInt32(MemoryLayout<ext_pledge_jsonline_socket_options>.size),
            flags: ownClock ? EXT_PLEDGE_SOCKET_OWN_CLOCK : 0, socket: Int(socket))
        let descriptor = descriptor ?? Data()
        let user = Unmanaged.passUnretained(policy).toOpaque()
        var created: OpaquePointer?
        let status = descriptor.withUnsafeBytes { bytes in
            withUnsafePointer(to: &over) { over in
                var options = ext_pledge_host_options(
                    abi_version: EXT_PLEDGE_HOST_ABI_VERSION,
                    struct_size: UInt32(MemoryLayout<ext_pledge_host_options>.size),
                    descriptor: bytes.bindMemory(to: UInt8.self).baseAddress, descriptor_len: bytes.count,
                    verify: { user, json, length in
                        let policy = Unmanaged<Policy>.fromOpaque(user!).takeUnretainedValue()
                        return policy.verify(Data(bytes: json!, count: length)) ? 0 : 1
                    },
                    authorize: { _, _, _ in 0 }, user: user)
                var backend = ext_pledge_backend_options(
                    struct_size: UInt32(MemoryLayout<ext_pledge_backend_options>.size),
                    kind: EXT_PLEDGE_BACKEND_JSONLINE_SOCKET, config: over,
                    config_size: MemoryLayout<ext_pledge_jsonline_socket_options>.size)
                return ext_pledge_host_create(&options, &backend, &created)
            }
        }
        try Self.check(status)
        host = created!
    }

    // Every call holds this object, so none is in flight here.
    deinit { ext_pledge_host_destroy(host) }

    /// Greets the guest. Call it once; if it throws, the session is over.
    public func start(timeoutMS: UInt32) throws {
        try Self.check(ext_pledge_host_start(host, max(1, timeoutMS)))
    }

    /// Whether the session takes calls.
    public var isReady: Bool { ext_pledge_host_get_state(host) == EXT_PLEDGE_HOST_READY }

    /// Makes one call and returns the payload of its answer. `payload` and the result are JSON.
    public func call(contract: String, version: String, operation: String, payload: Data = Data("{}".utf8),
                     timeoutMS: UInt32) throws -> Data {
        guard let value = try? JSONSerialization.jsonObject(with: payload, options: .fragmentsAllowed) else {
            throw HostError.engine("invalid")
        }
        let input = try JSONSerialization.data(withJSONObject: [
            "contract": ["name": contract, "version": version], "operation": operation, "payload": value,
        ] as [String: Any])
        var options = ext_pledge_call_options(
            struct_size: UInt32(MemoryLayout<ext_pledge_call_options>.size), timeout_ms: max(1, timeoutMS),
            cancel: nil, value: nil)
        var output = ext_pledge_buffer()
        let status = input.withUnsafeBytes {
            ext_pledge_host_call(host, $0.bindMemory(to: UInt8.self).baseAddress, $0.count, &options, &output)
        }
        defer { ext_pledge_buffer_free(&output) }
        try Self.check(status)
        // The engine has checked the envelope: it holds either an error or a payload.
        guard let answer = try JSONSerialization.jsonObject(with: Data(bytes: output.data, count: output.len)) as? [String: Any] else {
            throw HostError.engine("invalid")
        }
        if let error = answer["error"] as? [String: Any] {
            throw HostError.remote(code: error["code"] as? String ?? "", message: error["message"] as? String ?? "")
        }
        return try JSONSerialization.data(withJSONObject: answer["payload"] ?? NSNull(), options: .fragmentsAllowed)
    }

    /// Ends the session and any call that is waiting, from any thread.
    public func close() { ext_pledge_host_close(host) }

    private static func check(_ status: ext_pledge_status) throws {
        guard status != EXT_PLEDGE_OK else { return }
        throw HostError.engine(String(cString: ext_pledge_code_name(status)))
    }
}
#endif
