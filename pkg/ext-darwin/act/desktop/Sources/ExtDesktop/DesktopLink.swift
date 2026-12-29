import Foundation

/// The provider's connection to the desktop guest inside a VM: `ext.io.pc/v1` JSON lines over the
/// VM's socket, one call at a time. What the VM sends is untrusted, so frames are bounded and an
/// answer that does not come in time ends the link, since the next call would read it as its own.
public final class DesktopLink {
    static let maxFrameBytes = 24 << 20

    private let descriptor: Int32
    private let onClose: () -> Void
    private let lock = NSLock()
    private var buffer = Data()
    private var plugin: Any = NSNull()
    private var surfaces: [String: String] = [:]
    private var count = 0
    private var open = true

    /// Takes `descriptor`, which `onClose` closes, and greets the guest.
    public init(descriptor: Int32, timeoutMS: Int64, onClose: @escaping () -> Void) throws {
        self.descriptor = descriptor
        self.onClose = onClose
        var on: Int32 = 1
        _ = setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
        do {
            let hello = try exchange(Data(#"{"apiVersion":"ext.io.pc/v1","id":"hello","operation":"session.hello","deadline":"9999-12-31T23:59:59Z"}"#.utf8), id: "hello",
                                     timeoutMS: timeoutMS)
            guard let described = hello["payload"] as? [String: Any], let identity = described["identity"],
                  let contracts = described["contracts"] as? [[String: Any]] else {
                throw DesktopError.unavailable("the desktop's VM runs no Ext guest")
            }
            plugin = identity
            for contract in contracts {
                for operation in contract["operations"] as? [[String: Any]] ?? [] {
                    if let name = contract["name"] as? String, let call = operation["name"] as? String {
                        surfaces["\(name) \(call)"] = operation["surface"] as? String ?? ""
                    }
                }
            }
        } catch {
            close()
            throw error
        }
    }

    deinit { close() }

    public var isOpen: Bool { lock.withLock { open } }

    public func close() {
        lock.withLock { closeLocked() }
    }

    private func closeLocked() {
        guard open else { return }
        open = false
        onClose()
    }

    /// Makes one call and returns its payload, a JSON object. The guest gets less time than the caller,
    /// so that a call that runs out of it is still answered.
    public func call(contract: String, operation: String, payload: [String: Any], timeoutMS: Int64) throws -> Data {
        var payload = payload
        let left = max(1, timeoutMS - 500)
        // A timeout out of range stays as it is, for the guest to refuse.
        if let asked = payload["timeout_ms"] as? NSNumber, !CFNumberIsFloatType(asked), asked.int64Value > left,
           asked.int64Value <= DesktopWire.maxTimeoutMS {
            payload["timeout_ms"] = left
        }
        lock.lock()
        defer { lock.unlock() }
        guard open else { throw DesktopError.unavailable("the desktop's VM is gone") }
        guard let surface = surfaces["\(contract) \(operation)"] else {
            throw DesktopError.unsupported("the desktop's VM does not serve this operation")
        }
        count += 1
        // The VM's clock is its own, so the deadline says nothing here; the timeout in the payload does.
        let request = try JSONSerialization.data(withJSONObject: [
            "apiVersion": "ext.io.pc/v1", "id": "c\(count)", "plugin": plugin, "operation": operation, "surface": surface,
            "contract": ["name": contract, "version": "v1"], "deadline": "9999-12-31T23:59:59Z", "payload": payload,
        ] as [String: Any])
        let reply = try exchange(request, id: "c\(count)", timeoutMS: timeoutMS)
        if let error = reply["error"] as? [String: Any] {
            throw DesktopError(code: error["code"] as? String ?? "", message: error["message"] as? String ?? "the desktop refused")
        }
        guard let answer = reply["payload"] as? [String: Any] else {
            closeLocked()
            throw DesktopError.unavailable("the desktop's VM broke the protocol")
        }
        return try JSONSerialization.data(withJSONObject: answer)
    }

    private func exchange(_ request: Data, id: String, timeoutMS: Int64) throws -> [String: Any] {
        do {
            let deadline = DispatchTime.now().uptimeNanoseconds + UInt64(max(1, timeoutMS)) * 1_000_000
            try send(request + [0x0A], deadline: deadline)
            let line = try receive(deadline: deadline)
            guard let reply = try? JSONSerialization.jsonObject(with: line) as? [String: Any], reply["id"] as? String == id else {
                throw DesktopError.unavailable("the desktop's VM broke the protocol")
            }
            return reply
        } catch {
            if open { closeLocked() }
            throw error
        }
    }

    private func ready(_ events: Int32, deadline: UInt64) throws {
        let now = DispatchTime.now().uptimeNanoseconds
        var on = pollfd(fd: descriptor, events: Int16(events), revents: 0)
        let left = deadline > now ? Int32(min((deadline - now) / 1_000_000 + 1, UInt64(Int32.max))) : 0
        let count = poll(&on, 1, left)
        if count == 0 { throw DesktopError.timeout("the desktop did not answer and was ended") }
        if count < 0 && errno != EINTR { throw DesktopError.unavailable("the desktop's VM is gone") }
    }

    private func send(_ data: Data, deadline: UInt64) throws {
        let flags = fcntl(descriptor, F_GETFL)
        _ = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK)
        try data.withUnsafeBytes { raw in
            var sent = 0
            while sent < raw.count {
                let n = write(descriptor, raw.baseAddress! + sent, raw.count - sent)
                if n > 0 { sent += n } else if n < 0 && errno == EAGAIN { try ready(POLLOUT, deadline: deadline) }
                else if n == 0 || errno != EINTR { throw DesktopError.unavailable("the desktop's VM is gone") }
            }
        }
    }

    private func receive(deadline: UInt64) throws -> Data {
        var chunk = [UInt8](repeating: 0, count: 1 << 16)
        var searched = 0
        while true {
            if let end = buffer[(buffer.startIndex + searched)...].firstIndex(of: 0x0A) {
                let line = Data(buffer[..<end])
                buffer = Data(buffer[(end + 1)...])
                return line
            }
            searched = buffer.count
            guard searched <= Self.maxFrameBytes else { throw DesktopError.limit("the desktop's answer is too large") }
            let n = read(descriptor, &chunk, chunk.count)
            if n > 0 { buffer.append(contentsOf: chunk[..<n]) } else if n < 0 && errno == EAGAIN { try ready(POLLIN, deadline: deadline) }
            else if n == 0 || errno != EINTR { throw DesktopError.unavailable("the desktop's VM is gone") }
        }
    }
}

extension DesktopError {
    /// An error the VM's guest reported. A code outside the contract's becomes `unavailable`.
    init(code: String, message: String) {
        switch code {
        case "invalid": self = .invalid(message)
        case "stale": self = .stale(message)
        case "limit": self = .limit(message)
        case "denied": self = .denied(message)
        case "unsupported": self = .unsupported(message)
        case "timeout": self = .timeout(message)
        case "canceled": self = .canceled(message)
        default: self = .unavailable(message)
        }
    }
}
