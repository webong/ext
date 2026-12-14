import Foundation
import ExtPluginGuest
import ExtPluginPeer
#if os(macOS)
import ExtSystem

public struct DisplayPointerApproval: Sendable {
    public let display: PointerDisplay
    public let operations: Set<String>
    public let leaseMilliseconds: UInt32
}

/// An app-owned display input capability. The owner must close/revoke it when
/// the authenticated host connection disconnects. Each lease also expires natively.
public actor DisplayPointerHost {
    public static let name = "system.pointer"
    public static let version = "v1"
    public static let inputs: Set<String> = ["move", "down", "up", "drag", "scroll"]
    private static let operations = ["displays", "session.open", "session.describe", "session.close"] + inputs.sorted().map { "session." + $0 }
    private struct Entry {
        let handle: String
        let session: DisplayPointerSession
        let operations: Set<String>
        let expiresAtMilliseconds: Int64
    }
    private let pointer: SystemDisplayPointer
    private let approve: @Sendable (DisplayPointerApproval) async throws -> Void
    private var entry: Entry?
    private var epoch = UUID()
    private var closed = false
    private var approvals = 0

    public init(pointer: SystemDisplayPointer = .init(), approve: @escaping @Sendable (DisplayPointerApproval) async throws -> Void) {
        self.pointer = pointer; self.approve = approve
    }

    public func revokeAll() throws {
        epoch = UUID()
        let previous = entry
        entry = nil
        try previous?.session.close()
    }
    public func close() throws { closed = true; try revokeAll() }

    public func makeService(identity: Identity, authorize: @escaping @Sendable (Call) async throws -> Void) throws -> PeerService {
        guard !closed else { throw Self.failure("closed") }
        return try PeerService(descriptor: Descriptor(identity: identity, contracts: [
            Contract(name: Self.name, version: Self.version, operations: Self.operations.map { Operation(name: $0) }),
        ]), authorize: authorize) { [weak self] call in
            guard let self else { throw Self.failure("closed") }
            return try await self.invoke(call)
        }
    }

    private func invoke(_ call: Call) async throws -> Data {
        guard !closed else { throw Self.failure("closed") }
        try Task.checkCancellation(); try call.checkDeadline()
        guard call.payload.count <= 16_384,
              let input = try? JSONSerialization.jsonObject(with: call.payload) as? [String: Any] else { throw Self.failure("invalid") }
        do {
            if call.operation == "displays" {
                guard input.isEmpty else { throw Self.failure("invalid") }
                let displays = try pointer.displays()
                return try JSONSerialization.data(withJSONObject: [
                    "displays": try JSONSerialization.jsonObject(with: JSONEncoder().encode(displays)),
                    "operations": Self.inputs.sorted(), "buttons": ["left", "right", "middle"], "scrollUnit": "pixel",
                    "maxLeaseMilliseconds": 60_000, "maxScrollDelta": 1_000_000,
                ], options: [.sortedKeys])
            }
            if call.operation == "session.open" {
                guard Set(input.keys) == ["display", "operations", "leaseMilliseconds"],
                      let raw = input["display"] as? [String: Any],
                      Set(raw.keys) == ["id", "x", "y", "width", "height", "coordinateSpace"],
                      let requested = input["operations"] as? [String], !requested.isEmpty,
                      Set(requested).count == requested.count, Set(requested).isSubset(of: Self.inputs), approvals < 64 else {
                    throw Self.failure("invalid")
                }
                struct Lease: Decodable { let leaseMilliseconds: UInt32 }
                let lease = try JSONDecoder().decode(Lease.self, from: call.payload).leaseMilliseconds
                guard (1...60_000).contains(lease) else { throw Self.failure("invalid") }
                let display = try JSONDecoder().decode(PointerDisplay.self, from: JSONSerialization.data(withJSONObject: raw))
                guard entry?.session.isClosed != false else { throw Self.failure("busy") }
                let currentEpoch = epoch
                approvals += 1
                defer { approvals -= 1 }
                try await approve(.init(display: display, operations: Set(requested), leaseMilliseconds: lease))
                try Task.checkCancellation(); try call.checkDeadline()
                guard !closed, epoch == currentEpoch else { throw Self.failure("denied") }
                guard entry?.session.isClosed != false else { throw Self.failure("busy") }
                let session = try pointer.openSession(display: display, maxDuration: Double(lease) / 1_000)
                let selection = Entry(handle: UUID().uuidString, session: session, operations: Set(requested),
                    expiresAtMilliseconds: Int64(Date().timeIntervalSince1970 * 1_000) + Int64(lease))
                entry = selection
                return try describe(selection)
            }
            guard let handle = input["handle"] as? String, let selection = entry, handle == selection.handle else { throw Self.failure("stale") }
            switch call.operation {
            case "session.describe":
                guard Set(input.keys) == ["handle"] else { throw Self.failure("invalid") }
                return try describe(selection)
            case "session.close":
                guard Set(input.keys) == ["handle"] else { throw Self.failure("invalid") }
                try selection.session.close()
                return try describe(selection)
            default:
                guard !selection.session.isClosed else { throw Self.failure("closed") }
                let operation = String(call.operation.dropFirst("session.".count))
                guard selection.operations.contains(operation) else { throw Self.failure("denied") }
                try perform(operation, input: input, session: selection.session)
                try call.checkDeadline()
                return Data("{}".utf8)
            }
        } catch let error as DesktopPointerError { throw Self.failure(error.code) }
        catch is DecodingError { throw Self.failure("invalid") }
    }

    private func describe(_ entry: Entry) throws -> Data {
        var value: [String: Any] = ["handle": entry.handle, "display": try JSONSerialization.jsonObject(with: JSONEncoder().encode(entry.session.display)),
            "operations": entry.operations.sorted(), "expiresAtMilliseconds": entry.expiresAtMilliseconds, "closed": entry.session.isClosed]
        if let error = entry.session.cleanupError { value["cleanupError"] = (error as? DesktopPointerError)?.code ?? "io" }
        return try JSONSerialization.data(withJSONObject: value, options: [.sortedKeys])
    }
    private func perform(_ operation: String, input: [String: Any], session: DisplayPointerSession) throws {
        func fields(_ names: Set<String>) throws {
            guard Set(input.keys) == names else { throw Self.failure("invalid") }
        }
        func point(_ key: String) throws -> DesktopPoint {
            guard let object = input[key] as? [String: Any], Set(object.keys) == ["x", "y"] else { throw Self.failure("invalid") }
            return try JSONDecoder().decode(DesktopPoint.self, from: JSONSerialization.data(withJSONObject: object))
        }
        func button() throws -> DesktopPointerButton {
            guard let value = input["button"] as? String, let button = DesktopPointerButton(rawValue: value) else { throw Self.failure("invalid") }
            return button
        }
        switch operation {
        case "move": try fields(["handle", "point"]); try session.move(to: point("point"))
        case "down": try fields(["handle", "point", "button"]); try session.down(at: point("point"), button: button())
        case "up": try fields(["handle", "point", "button"]); try session.up(at: point("point"), button: button())
        case "drag": try fields(["handle", "point", "end", "button"]); try session.drag(from: point("point"), to: point("end"), button: button())
        case "scroll":
            try fields(["handle", "point", "deltaX", "deltaY"])
            struct Delta: Decodable { let deltaX: Int; let deltaY: Int }
            let delta = try JSONDecoder().decode(Delta.self, from: JSONSerialization.data(withJSONObject: input))
            try session.scroll(at: point("point"), deltaX: delta.deltaX, deltaY: delta.deltaY)
        default: throw Self.failure("unsupported")
        }
    }
    private static func failure(_ code: String) -> RemoteError { RemoteError(code: code, message: "display pointer operation " + code) }
}
#endif
