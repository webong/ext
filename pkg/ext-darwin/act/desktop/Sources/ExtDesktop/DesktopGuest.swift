import ExtHost
import Foundation

/// The desktop guest inside a VM, over the VM's socket. The engine hosts it, so what it sends is
/// checked and bounded there; this adds what the desktop contracts say about time and errors.
final class DesktopGuest {
    private let host: SocketHost

    /// Takes over `socket` and greets the guest. The VM came from the caller's own image, so whatever
    /// guest it runs is the one that was asked for.
    init(socket: Int32, timeoutMS: Int64) throws {
        do {
            host = try SocketHost(socket: socket, ownClock: true)
        } catch {
            close(socket)
            throw DesktopError(host: error)
        }
        do {
            try host.start(timeoutMS: Self.bounded(timeoutMS))
        } catch {
            throw DesktopError(host: error)
        }
    }

    var isOpen: Bool { host.isReady }

    func end() { host.close() }

    /// Makes one call and returns its payload, a JSON object. The guest gets less time than the caller,
    /// so that a call that runs out of it is still answered.
    func call(contract: String, operation: String, payload: [String: Any], timeoutMS: Int64) throws -> Data {
        var payload = payload
        let left = max(1, timeoutMS - 500)
        // A timeout out of range stays as it is, for the guest to refuse.
        if let asked = payload["timeout_ms"] as? NSNumber, !CFNumberIsFloatType(asked), asked.int64Value > left,
           asked.int64Value <= DesktopWire.maxTimeoutMS {
            payload["timeout_ms"] = left
        }
        do {
            return try host.call(contract: contract, version: "v1", operation: operation,
                                 payload: JSONSerialization.data(withJSONObject: payload), timeoutMS: Self.bounded(timeoutMS))
        } catch {
            throw DesktopError(host: error)
        }
    }

    private static func bounded(_ timeoutMS: Int64) -> UInt32 { UInt32(clamping: max(1, timeoutMS)) }
}

extension DesktopError {
    /// What the engine or the VM's guest reported. A code outside the contract's becomes `unavailable`.
    init(host error: Error) {
        switch error as? HostError {
        case .remote("invalid", let message): self = .invalid(message)
        case .remote("stale", let message): self = .stale(message)
        case .remote("limit", let message): self = .limit(message)
        case .remote("denied", let message): self = .denied(message)
        case .remote("unsupported", let message): self = .unsupported(message)
        case .remote("timeout", let message): self = .timeout(message)
        case .remote("canceled", let message): self = .canceled(message)
        case .remote(_, let message): self = .unavailable(message)
        case .engine("timeout"): self = .timeout("the desktop did not answer and was ended")
        case .engine("unsupported"): self = .unsupported("the desktop's VM does not serve this operation")
        case .engine("invalid"), .engine("mismatch"), .engine("protocol"):
            self = .unavailable("the desktop's VM broke the protocol")
        case .engine, nil: self = .unavailable("the desktop's VM is gone")
        }
    }
}
