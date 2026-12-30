import ExtHost
import Foundation

/// The desktop guest inside a VM, over the VM's socket. The engine hosts it, so what it sends is
/// checked and bounded there; this adds what the desktop contracts say about errors.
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

    /// Makes one call and returns its answer. A guest that has not answered in time has ended.
    func call(contract: String, operation: String, request: Data, timeoutMS: Int64) throws -> Data {
        do {
            return try host.call(contract: contract, version: "v1", operation: operation,
                                 payload: request, timeoutMS: Self.bounded(timeoutMS))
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
        case .remote(let code, let message): self.init(code: code, message: message)
        case .engine("timeout"): self = .timeout("the desktop did not answer and was ended")
        case .engine("unsupported"): self = .unsupported("the desktop's VM does not serve this operation")
        case .engine("invalid"), .engine("mismatch"), .engine("protocol"):
            self = .unavailable("the desktop's VM broke the protocol")
        case .engine, nil: self = .unavailable("the desktop's VM is gone")
        }
    }
}
