#if os(macOS)
import ExtPluginGuest
import Foundation

/// One live advertisement. Only connect verifies the serving endpoint.
public struct PeerAdvertisement: Equatable, Sendable {
    public let namespace: String
    public let sessionID: String
    public let descriptor: Descriptor
    public let bindingDigest: String

    // Keep the complete native pin, including optional fields a typed
    // descriptor might omit when encoded again.
    private let advertisement: Data

    fileprivate init(_ result: [String: Any]) throws {
        var row = result
        guard let session = row["session"] as? [String: String],
              let namespace = session["namespace"], let id = session["id"],
              let digest = row.removeValue(forKey: "binding_digest") as? String,
              let raw = row["descriptor"] as? [String: Any] else { throw PeerError.invalid }
        self.namespace = namespace
        sessionID = id
        bindingDigest = digest
        descriptor = try JSONDecoder().decode(Descriptor.self, from: LivePeer.encode(raw))
        advertisement = try LivePeer.encode(row)
    }

    fileprivate func exchange(_ input: Data, ledger: PeerLedger, check: () throws -> Void) throws -> Data {
        let pin: [String: Any] = try LivePeer.decode(advertisement)
        return try LivePeer.exchange(["mode": "client", "advertisement": pin, "binding_digest": bindingDigest],
                                     input: input, ledger: ledger, check: check)
    }
}

/// Publishes and consumes Ext contracts through the C peer runtime and a
/// caller-selected shared file ledger on macOS.
public struct PeerHost: Sendable {
    private let ledger: PeerLedger

    public init(ledgerPath: String) throws {
        ledger = try PeerLedger(path: ledgerPath)
    }

    public func discover() throws -> [PeerAdvertisement] {
        try PeerError.translating { try list() }
    }

    private func list(check: () throws -> Void = {}) throws -> [PeerAdvertisement] {
        let result = try LivePeer.exchange(["mode": "directory"], input: LivePeer.encode(["operation": "list"]),
                                           ledger: ledger, check: check)
        let rows: [[String: Any]] = try LivePeer.decode(result)
        return try rows.map(PeerAdvertisement.init)
    }

    /// Keep the returned publication for as long as the service should be discoverable.
    public func publish(_ service: PeerService) throws -> PeerPublication {
        try PeerError.translating { try PeerPublication(service: service, ledger: ledger) }
    }

    /// Select an exact identity and contract, optionally narrowed to one known
    /// session. The returned session admits only the listed operations.
    /// Supply an app-reviewed expected descriptor to constrain the peer's
    /// declared operation surface. An omitted descriptor accepts the selected
    /// same-user advertisement after the native handshake verifies its pin.
    public func connect(identity: Identity, contract: ContractRef, operations: Set<String>,
                        sessionID: String? = nil, expectedDescriptor: Descriptor? = nil) async throws -> PeerSession {
        guard !operations.isEmpty else { throw PeerError.invalid }
        return try await PeerWork.run { cancellation in
            func check() throws {
                if cancellation.isClosed { throw CancellationError() }
            }
            var selection: [String: Any] = [
                "identity": try JSONSerialization.jsonObject(with: JSONEncoder().encode(identity)),
                "contract": try JSONSerialization.jsonObject(with: JSONEncoder().encode(contract)),
            ]
            if let sessionID {
                // Swift's ID-only API predates the native namespace/id pair.
                // Resolve the namespace from C, including non-Swift publishers.
                guard sessionID.range(of: #"^[A-Za-z0-9][A-Za-z0-9._:+/-]{0,255}\z"#,
                                      options: .regularExpression) != nil else { throw PeerError.invalid }
                guard let ad = try list(check: check).first(where: { $0.sessionID == sessionID })
                else { throw PeerError.notFound }
                selection["session"] = ["namespace": ad.namespace, "id": sessionID]
            }
            let input = try LivePeer.encode(["operation": "select", "selection": selection])
            let result = try LivePeer.exchange(["mode": "directory"], input: input, ledger: ledger, check: check)
            let selected = try PeerAdvertisement(LivePeer.decode(result))
            if let expectedDescriptor {
                let review = try JSONEncoder().encode(["selected": expectedDescriptor, "actual": selected.descriptor])
                _ = try LivePeer.invoke(0, "descriptor.match", review)
            }
            let declared = selected.descriptor.contracts.flatMap(\.operations)
            guard operations.isSubset(of: Set(declared.map(\.name))) else { throw PeerError.denied }
            // The C worker verifies the handshake and rechecks the ledger pin.
            _ = try selected.exchange(LivePeer.encode(["operation": "descriptor"]), ledger: ledger, check: check)
            return PeerSession(ledger: ledger, selected: selected, contract: contract, operations: operations)
        }
    }
}

/// A verified pin. Each call uses its own native client, so detaching a
/// consumer never shuts down a provider or another consumer.
public final class PeerSession: Sendable {
    public var descriptor: Descriptor { selected.descriptor }
    public var sessionID: String { selected.sessionID }
    private let ledger: PeerLedger
    private let selected: PeerAdvertisement
    private let contract: ContractRef
    private let operations: Set<String>
    private let active = PeerLifetime()

    fileprivate init(ledger: PeerLedger, selected: PeerAdvertisement, contract: ContractRef, operations: Set<String>) {
        self.ledger = ledger
        self.selected = selected
        self.contract = contract
        self.operations = operations
    }

    /// Invoke one authorized operation with an optional JSON payload.
    public func call(_ operation: String, payload: Data = Data()) async throws -> Data {
        try active.check()
        guard operations.contains(operation),
              let declared = descriptor.contracts.first?.operations.first(where: { $0.name == operation })
        else { throw PeerError.denied }
        let result = try await PeerWork.run { [self] cancellation in
            let clock = ISO8601DateFormatter()
            clock.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
            let deadline = clock.string(from: Date().addingTimeInterval(Double(PeerWire.callMilliseconds) / 1000))
            let request = PeerWire.Request(id: UUID().uuidString.lowercased(), plugin: descriptor.identity,
                                           contract: contract, operation: operation, surface: declared.surface,
                                           deadline: deadline)
            let input = Data(#"{"operation":"call","request":"#.utf8)
                + (try request.frame(payload: payload)) + Data("}".utf8)
            let response = try selected.exchange(input, ledger: ledger) {
                if cancellation.isClosed { throw CancellationError() }
                try active.check()
            }
            return try PeerWire.result(response)
        }
        try active.check()
        return result
    }

    public func close() { active.close() }
}
#endif
