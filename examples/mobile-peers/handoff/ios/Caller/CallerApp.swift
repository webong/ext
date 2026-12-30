import ExtGuest
import ExtPeerMobile
import SwiftUI
import UIKit

@main
struct CallerApp: App {
    var body: some Scene {
        WindowGroup {
            Text("Ext handoff caller").padding()
                .onOpenURL { url in Caller.shared.receive(url) }
                .onReceive(NotificationCenter.default.publisher(for: UIApplication.didBecomeActiveNotification)) { _ in
                    Caller.shared.callOnce()
                }
        }
    }
}

/// Calls the provider of example.echo/v1 by Universal Links, given its universal_link binding
/// (Application Support/provider-binding.json, which the example's script puts there):
///
/// 1. validate the binding and let mobile.peer.select choose, allowing the switch to the provider;
/// 2. seal the request to the provider's key, in the fragment of a link to the provider's path;
/// 3. open it, for the provider's app only: iOS opens the provider, which answers with a link to
///    this app's path;
/// 4. open the answer, checking it is from the pinned key and the descriptor the binding recorded.
///
/// What it sees goes to Application Support/status/caller.json.
@MainActor
final class Caller {
    static let shared = Caller()

    private var client: HandoffClient?
    private var sent = false

    /// Once per launch: the caller comes back to the front when the answer arrives, and that is not
    /// a reason to ask again.
    func callOnce() {
        guard !sent else { return }
        sent = true
        do {
            let file = try Handoff.directory().appendingPathComponent("provider-binding.json")
            guard let found = try? Data(contentsOf: file) else {
                Handoff.report("caller", ["state": "no_binding"])
                return
            }
            let binding = try select(found)
            guard let transport = binding["transport"] as? [String: Any],
                  let url = transport["url"] as? String,
                  var publicKey = transport["publicKey"] as? String,
                  let digest = binding["descriptorDigest"] as? String else { throw MobilePeerError.invalid }
            let env = ProcessInfo.processInfo.environment
            if env["EXT_HANDOFF_WRONG_KEY"] == "1" {
                // A key the provider does not hold: it cannot open the request and sends nothing.
                publicKey = MobilePeerIdentityKey().publicKeyBase64URL
            }
            let text = env["EXT_HANDOFF_TEXT"] ?? "hello by link"
            let client = HandoffClient(identityKey: try Handoff.identityKey(),
                                       callbackURL: "https://\(Handoff.domain)/caller/callback")
            self.client = client
            let request = try client.makeRequestURL(
                providerURL: url, providerPublicKey: publicKey, targetIdentity: Handoff.identity,
                contract: ContractRef(name: "example.echo", version: "v1"), operation: "echo",
                payload: try JSONSerialization.data(withJSONObject: ["text": text]),
                expectedDescriptorDigest: digest, lifetimeSeconds: 60)
            Handoff.report("caller", ["state": "sent"])
            // Only the provider's app: with no app claiming the link, iOS would open it in Safari.
            UIApplication.shared.open(request.url, options: [.universalLinksOnly: true]) { opened in
                if !opened { Handoff.report("caller", ["state": "no_provider"]) }
            }
        } catch {
            Handoff.report("caller", ["state": "failed", "error": Handoff.code(error)])
        }
    }

    func receive(_ url: URL) {
        guard let client else {
            // This example keeps its pending requests in memory, so an answer for a caller that has
            // since been restarted finds nothing to match, and is dropped. An app that must take it
            // gives HandoffClient a pendingFileURL, a replay cache with a file and a kept key.
            Handoff.report("caller", ["state": "unexpected_answer"])
            return
        }
        do {
            let payload = try client.receiveResponse(url: url)
            let text = (try JSONSerialization.jsonObject(with: payload) as? [String: Any])?["text"] as? String
            Handoff.report("caller", ["state": "answered", "text": text ?? ""])
        } catch {
            Handoff.report("caller", ["state": "refused_answer", "error": Handoff.code(error)])
        }
    }

    private func select(_ binding: Data) throws -> [String: Any] {
        let candidate = try MobilePeerServices.validateBinding(binding)
        let requirement = try JSONSerialization.data(withJSONObject: [
            "contract": ["name": "example.echo", "version": "v1"], "operation": "echo",
        ])
        // A handoff brings the provider to the front; the caller says that is acceptable.
        let policy = try JSONSerialization.data(withJSONObject: ["allowForegroundSwitch": true])
        let chosen = try MobilePeerServices.selectPeer(candidates: [candidate], requirement: requirement, policy: policy)
        guard let object = try JSONSerialization.jsonObject(with: chosen) as? [String: Any] else {
            throw MobilePeerError.invalid
        }
        return object
    }
}
