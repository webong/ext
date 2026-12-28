import Foundation

/// Policy-driven mobile peer resolver backed by the C `mobile.peer.select`
/// service. Combines durable bindings from an optional `AppGroupLedger` with
/// live/ephemeral candidates (such as local Wasm addons or active paired
/// sessions) without hardcoding any product or facilitator app.
public final class MobilePeerResolver: Sendable {
    private let ledger: AppGroupLedger?

    public init(ledger: AppGroupLedger? = nil) {
        self.ledger = ledger
    }

    public func resolve(
        requirement: Data,
        runtimeCandidates: [Data] = [],
        policy: Data? = nil
    ) throws -> Data {
        var candidates = runtimeCandidates
        if let ledger {
            candidates.append(contentsOf: try ledger.listBindings())
        }
        return try MobilePeerServices.selectPeer(
            candidates: candidates,
            requirement: requirement,
            policy: policy
        )
    }
}
