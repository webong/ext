import ExtPluginGuest
import ExtPluginPeer
import Foundation
#if os(macOS)
import ExtSystem

/// Publishes only owner-registered typed Apple Event commands. The embedding
/// app owns approval, its transport and macOS Automation consent.
public actor AppleEventCommandHost {
    typealias Sender = @Sendable (AppleEventTarget, AppleEventCommand, [AppleEventParameter], TimeInterval) throws -> AppleEventValue
    private struct Entry: Sendable {
        let handle: String
        let target: AppleEventTarget
        let command: AppleEventCommand
        let permit = DispatchPermit()
    }
    private let approve: @Sendable (AppleEventInvocation) async throws -> Void
    private let send: Sender
    private var entries: [String: Entry] = [:]
    private var closed = false
    private var activeInvocations = 0

    public init(approve: @escaping @Sendable (AppleEventInvocation) async throws -> Void) {
        self.approve = approve
        self.send = { target, command, arguments, timeout in
            try SystemAppleEvent.send(target: target, eventClass: command.eventClass, eventID: command.eventID,
                                      parameters: arguments, timeout: timeout, maxReplyBytes: command.maxReplyBytes)
        }
    }

    init(approve: @escaping @Sendable (AppleEventInvocation) async throws -> Void, send: @escaping Sender) {
        self.approve = approve; self.send = send
    }

    /// A replacement receives a new handle. Resolve a running target with
    /// SystemAppleEvent.target; neither registration nor invocation launches it.
    public func register(_ command: AppleEventCommand, target: AppleEventTarget) throws {
        guard !closed else { throw Self.closedError }
        try command.validate()
        guard !target.bundleIdentifier.isEmpty, target.bundleIdentifier.utf8.count <= 1_024,
              !target.bundleIdentifier.contains("\0"), target.processIdentifier > 0, target.launchMilliseconds > 0,
              entries[command.id] != nil || entries.count < 64 else { throw Self.invalid }
        entries[command.id]?.permit.cancel()
        entries[command.id] = Entry(handle: UUID().uuidString, target: target, command: command)
    }

    public func unregister(command: String) { entries.removeValue(forKey: command)?.permit.cancel() }

    /// Cancels pending approvals and rejects future calls. A native event that
    /// was already dispatched cannot be undone; its wait remains deadline-bound.
    public func close() {
        closed = true
        for entry in entries.values { entry.permit.cancel() }
        entries.removeAll()
    }

    public func makeService(identity: Identity, authorize: @escaping @Sendable (Call) async throws -> Void) throws -> PeerService {
        guard !closed else { throw Self.closedError }
        let descriptor = Descriptor(identity: identity, contracts: [
            Contract(name: AppleEventContract.name, version: AppleEventContract.version, operations: [
                Operation(name: AppleEventContract.describe), Operation(name: AppleEventContract.invoke),
            ]),
        ])
        return try PeerService(descriptor: descriptor, authorize: authorize) { [weak self] call in
            guard let self else { throw Self.closedError }
            return try await self.invoke(call)
        }
    }

    private func invoke(_ call: Call) async throws -> Data {
        guard !closed else { throw Self.closedError }
        try Task.checkCancellation()
        try call.checkDeadline()
        guard call.payload.count <= 2 * AppleEventContract.maximumBytes,
              let fields = try? JSONSerialization.jsonObject(with: call.payload) as? [String: Any] else { throw Self.invalid }
        switch call.operation {
        case AppleEventContract.describe:
            guard fields.isEmpty else { throw Self.invalid }
            let commands = entries.values.sorted { $0.command.id < $1.command.id }.map { entry in
                AppleEventContract.Command(id: entry.command.id, handle: entry.handle, target: entry.target,
                    arguments: entry.command.parameters.map { .init(name: $0.name, type: $0.type) },
                    replyType: entry.command.replyType, maxArgumentBytes: entry.command.maxArgumentBytes,
                    maxReplyBytes: entry.command.maxReplyBytes, timeoutMilliseconds: entry.command.timeoutMilliseconds)
            }
            return try JSONEncoder().encode(["commands": commands])
        case AppleEventContract.invoke:
            guard activeInvocations < 64 else {
                throw RemoteError(code: "busy", message: "too many pending Apple Event commands")
            }
            activeInvocations += 1
            defer { activeInvocations -= 1 }
            guard Set(fields.keys) == ["command", "handle", "arguments"],
                  let command = fields["command"] as? String, let handle = fields["handle"] as? String,
                  let arguments = fields["arguments"] as? [String: Any] else { throw Self.invalid }
            guard let entry = entries[command] else { throw Self.denied }
            guard entry.handle == handle else { throw Self.stale }
            let encoded = try JSONSerialization.data(withJSONObject: arguments, options: [.sortedKeys])
            guard encoded.count <= entry.command.maxArgumentBytes else { throw Self.tooLarge }
            let values: [String: AppleEventContract.Value]
            do { values = try JSONDecoder().decode([String: AppleEventContract.Value].self, from: encoded) }
            catch { throw Self.invalid }
            guard Set(values.keys) == Set(entry.command.parameters.map(\.name)),
                  entry.command.parameters.allSatisfy({ values[$0.name]?.type == $0.type }) else { throw Self.invalid }
            try await approve(AppleEventInvocation(command: command, target: entry.target, arguments: values))
            try Task.checkCancellation()
            try call.checkDeadline()
            guard !closed else { throw Self.closedError }
            guard entries[command]?.handle == handle else { throw Self.stale }
            let parameters = entry.command.parameters.map { AppleEventParameter(keyword: $0.keyword, value: values[$0.name]!.native) }
            let sender = send
            let callPermit = DispatchPermit()
            // The blocking native wait must not keep the actor from detaching
            // registrations or invalidating approvals.
            let value: AppleEventValue
            do {
                value = try await withTaskCancellationHandler {
                    try await Task.detached {
                        try call.checkDeadline()
                        let milliseconds = min(call.remainingMilliseconds, entry.command.timeoutMilliseconds)
                        guard milliseconds > 0 else { throw Self.timeout }
                        try callPermit.begin()
                        try entry.permit.begin()
                        return try sender(entry.target, entry.command, parameters, Double(milliseconds) / 1_000)
                    }.value
                } onCancel: { callPermit.cancel() }
            } catch let error as SystemAppleEventError {
                throw RemoteError(code: error.code, message: "Apple Event command failed")
            }
            try Task.checkCancellation()
            try call.checkDeadline()
            guard !closed, entries[command]?.handle == handle else { throw Self.stale }
            let result = AppleEventContract.Value(value)
            guard result.type == entry.command.replyType else {
                throw RemoteError(code: "unsupported", message: "Apple Event reply type is unsupported")
            }
            let reply = try JSONEncoder().encode(result)
            guard reply.count <= entry.command.maxReplyBytes else { throw Self.tooLarge }
            return reply
        default: throw RemoteError(code: "unsupported", message: "unsupported Apple Event operation")
        }
    }

    private static let invalid = RemoteError(code: "invalid", message: "invalid Apple Event command payload")
    private static let denied = RemoteError(code: "denied", message: "Apple Event command is not registered")
    private static let stale = RemoteError(code: "stale", message: "Apple Event command registration changed")
    private static let closedError = RemoteError(code: "closed", message: "Apple Event command host is closed")
    private static let tooLarge = RemoteError(code: "too_large", message: "Apple Event command exceeds its byte limit")
    private static let timeout = RemoteError(code: "timeout", message: "Apple Event command timed out")
}

/// Withdrawal and cancellation invalidate native work that has not begun.
private final class DispatchPermit: @unchecked Sendable {
    private let lock = NSLock()
    private var valid = true
    func cancel() { lock.lock(); valid = false; lock.unlock() }
    func begin() throws {
        lock.lock(); defer { lock.unlock() }
        guard valid else { throw RemoteError(code: "stale", message: "Apple Event command was detached") }
    }
}
#endif
