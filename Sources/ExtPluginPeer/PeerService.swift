import CExtEngine
import ExtPluginGuest
import Foundation

/// Discovery, admission and transport failures. A failure reported by the
/// app's operation is an ExtPluginGuest.RemoteError.
public enum PeerError: Error, Equatable, Sendable {
    case invalid
    case notFound
    case ambiguous
    case mismatch
    case denied
    case closed
    case timeout
    case unavailable
    case ledger(Int32)
    case socket(Int32)
}

/// One app-owned Ext contract. The owner supplies admission and dispatch. An
/// embedding transport authenticates its caller before exposing this endpoint.
/// Keep any per-caller policy in the app. The request's plugin identity names
/// the service, and does not authenticate the caller.
public final class PeerService: Sendable {
    public let descriptor: Descriptor
    private let admission: Admission
    private let active = PeerLifetime()
    private let authorize: @Sendable (Call) async throws -> Void
    private let handler: @Sendable (Call) async throws -> Data

    public init(descriptor: Descriptor, authorize: @escaping @Sendable (Call) async throws -> Void,
                handler: @escaping @Sendable (Call) async throws -> Data) throws {
        guard descriptor.contracts.count == 1, descriptor.reverse.isEmpty else { throw PeerError.invalid }
        self.descriptor = descriptor
        self.authorize = authorize
        self.handler = handler
        self.admission = try Admission(descriptor: descriptor)
    }

    /// Returns the Ext descriptor on a transport supplied by an embedding app.
    public func descriptorJSON() throws -> Data {
        try active.check()
        return try admission.guest.descriptorJSON()
    }

    /// Serves one complete ext.io.pc/v1 request on an embedding transport.
    /// The engine checks the contract before admission. The app should check
    /// the call deadline before running operations that suspend.
    public func invoke(_ request: Data) async throws -> Data {
        try await invoke(request, deadlineMilliseconds: nil, beforeDispatch: {})
    }

    func invoke(_ request: Data, deadlineMilliseconds: Int64?,
                beforeDispatch: () throws -> Void) async throws -> Data {
        try active.check()
        try Task.checkCancellation()
        let (candidate, reply) = try admission.admit(request, deadlineMilliseconds: deadlineMilliseconds)
        guard let call = candidate else { return reply }
        do {
            try await authorize(call)
        } catch let error as RemoteError {
            if let response = try? PeerWire.reply(id: call.id, error: error) { return response }
            return try PeerWire.failure(id: call.id)
        } catch {
            return try PeerWire.reply(id: call.id, error: RemoteError(code: "denied", message: "peer admission denied"))
        }
        // A publication may have been withdrawn while the owner considered
        // the call. Check again before dispatch, outside application error mapping.
        try beforeDispatch()
        try active.check()
        do {
            try Task.checkCancellation()
            try call.checkDeadline()
            let payload = try await handler(call)
            try call.checkDeadline()
            return try PeerWire.reply(id: call.id, payload: payload.isEmpty ? Data("null".utf8) : payload)
        } catch let error as RemoteError {
            if let response = try? PeerWire.reply(id: call.id, error: error) { return response }
            return try PeerWire.failure(id: call.id)
        } catch is DeadlineExceeded {
            return try PeerWire.reply(id: call.id, error: RemoteError(code: "timeout", message: "peer call timed out"))
        } catch {
            return try PeerWire.failure(id: call.id)
        }
    }

    var isClosed: Bool { active.isClosed }

    /// Closes this endpoint. Operations already running remain app-owned.
    public func close() {
        active.close()
    }
}

/// The same C guest used by a plugin validates the full request synchronously.
/// The admitted call then runs asynchronously, outside the validation lock.
private final class Admission: @unchecked Sendable {
    let guest: Guest
    private let slot: Slot

    private final class Slot: @unchecked Sendable {
        let lock = NSLock()
        var call: Call?
    }

    init(descriptor: Descriptor) throws {
        let slot = Slot()
        self.slot = slot
        self.guest = try Guest(descriptor: descriptor, maxCallMilliseconds: PeerWire.callMilliseconds) { call in
            // Guest invokes its handler synchronously with Slot.lock held.
            slot.call = call
            return Data()
        }
    }

    func admit(_ request: Data, deadlineMilliseconds: Int64?) throws -> (Call?, Data) {
        slot.lock.lock()
        defer {
            slot.call = nil
            slot.lock.unlock()
        }
        var timeout = PeerWire.callMilliseconds
        if let deadlineMilliseconds {
            let remaining = deadlineMilliseconds - Int64(Date().timeIntervalSince1970 * 1_000)
            guard remaining > 0 else { throw PeerError.timeout }
            timeout = min(timeout, UInt32(clamping: remaining))
        }
        let response = try guest.invoke(request, timeoutMilliseconds: timeout)
        return (slot.call, response)
    }
}

final class PeerLifetime: @unchecked Sendable {
    private let lock = NSLock()
    private var closed = false

    var isClosed: Bool {
        lock.lock()
        defer { lock.unlock() }
        return closed
    }

    func check() throws {
        if isClosed { throw PeerError.closed }
    }

    func close() {
        lock.lock()
        closed = true
        lock.unlock()
    }
}

enum PeerWire {
    static let callMilliseconds: UInt32 = 5_000
    static let maxFrame = Int(24 * 1024 * 1024)

    static func validate(_ data: Data) throws {
        guard !data.isEmpty, data.count <= maxFrame else { throw PeerError.invalid }
        let status = data.withUnsafeBytes { raw in
            ext_plugin_host_validate_json(raw.bindMemory(to: UInt8.self).baseAddress, raw.count)
        }
        guard status == ext_plugin_status(EXT_PLUGIN_OK) else { throw PeerError.invalid }
    }

    struct Request: Encodable {
        let apiVersion = ExtPluginGuest.apiVersion
        let id: String
        let plugin: Identity
        let contract: ContractRef
        let operation: String
        let surface: String?
        let deadline: String

        func frame(payload: Data) throws -> Data {
            var frame = try JSONEncoder().encode(self)
            if !payload.isEmpty {
                try PeerWire.validate(payload)
                frame.removeLast()
                frame += Data(",\"payload\":".utf8) + payload + Data("}".utf8)
            }
            try PeerWire.validate(frame)
            return frame
        }
    }

    private struct ResponseHeader: Codable {
        let apiVersion: String
        let id: String
    }

    static func reply(id: String, payload: Data) throws -> Data {
        try response(id: id, field: "payload", value: payload)
    }

    static func reply(id: String, error: RemoteError) throws -> Data {
        try check(error)
        return try response(id: id, field: "error", value: JSONEncoder().encode(error))
    }

    static func failure(id: String) throws -> Data {
        try reply(id: id, error: RemoteError(code: "operation_failed", message: "plugin operation failed"))
    }

    private static func response(id: String, field: String, value: Data) throws -> Data {
        try validate(value)
        var frame = try JSONEncoder().encode(ResponseHeader(apiVersion: ExtPluginGuest.apiVersion, id: id))
        frame.removeLast()
        frame += Data(",\"\(field)\":".utf8) + value + Data("}".utf8)
        try validate(frame)
        return frame
    }

    // C has already validated the envelope, correlation ID and public error.
    static func result(_ response: Data) throws -> Data {
        let bytes = Array(response)
        if let payload = rawMember(in: bytes, key: "payload") { return Data(payload) }
        guard let value = rawMember(in: bytes, key: "error") else { throw PeerError.invalid }
        throw try JSONDecoder().decode(RemoteError.self, from: Data(value))
    }

    private static func check(_ error: RemoteError) throws {
        let retry = error.retryAfterMilliseconds ?? 0
        guard error.code.range(of: #"^[a-z0-9][a-z0-9._/-]{0,255}\z"#, options: .regularExpression) != nil,
              error.message.utf8.count <= 4096, (0...31_536_000_000).contains(retry)
        else { throw PeerError.invalid }
    }
}
