import ExtGuest
import ExtPeer
import ExtPeerMobile
import SwiftUI
import UIKit

@main
struct ProviderApp: App {
    var body: some Scene {
        WindowGroup {
            Text("Ext handoff provider").padding()
                // iOS hands the app a Universal Link it claims here, whether it was running or not.
                .onOpenURL { url in Task { await Provider.shared.answer(url) } }
                .task { Provider.shared.start() }
        }
    }
}

/// Serves example.echo/v1 by Universal Links: a caller opens
/// https://<domain>/provider/handoff#ext=<sealed request>, iOS opens this app, and it answers by
/// opening the caller's https://<domain>/caller/callback#ext=<sealed answer>. Nothing needs to be
/// running beforehand, and nothing passes through the domain's server: the envelope is in the
/// fragment, which is never sent to it.
@MainActor
final class Provider {
    static let shared = Provider()

    private var state: (responder: HandoffResponder, service: PeerService)?

    func start() {
        do { _ = try ready() } catch { Handoff.report("provider", ["state": "failed", "error": Handoff.code(error)]) }
    }

    private func ready() throws -> (responder: HandoffResponder, service: PeerService) {
        if let state { return state }
        let key = try Handoff.identityKey()
        let service = try PeerService(
            descriptor: Descriptor(identity: Handoff.identity, contracts: [Handoff.contract]),
            authorize: { _ in },
            handler: { call in call.payload })
        try writeBinding(service: service, key: key)
        let made = (HandoffResponder(identityKey: key), service)
        state = made
        Handoff.report("provider", ["state": "ready", "domain": Handoff.domain])
        return made
    }

    func answer(_ url: URL) async {
        do {
            let (responder, service) = try ready()
            let answer = try await responder.handleRequest(
                url: url, service: service, authorizeCaller: Self.authorize, lifetimeSeconds: 60)
            // The answer goes to the caller's app or nowhere, never to Safari's history.
            let opened = await UIApplication.shared.open(answer, options: [.universalLinksOnly: true])
            Handoff.report("provider", ["state": opened ? "answered" : "no_caller", "domain": Handoff.domain])
        } catch {
            // A link this provider can't open (another key, tampered, expired, replayed) gets no
            // answer: there is no caller it could trust to send one to.
            Handoff.report("provider", ["state": "refused", "error": Handoff.code(error)])
        }
    }

    /// Who may call: the key that signed the request. A provider keeps the keys the user approved
    /// and asks about an unknown one before answering; the example admits any caller to its echo.
    private static let authorize: @Sendable (HandoffResponder.CallerContext) async throws -> Void = { caller in
        guard caller.contract.name == "example.echo", caller.operation == "echo" else { throw MobilePeerError.denied }
    }

    /// The universal_link binding a caller needs: where the provider's links go and the key it
    /// answers with. A caller gets it by pairing or from a directory; the example's script copies it
    /// to the caller, playing that part.
    private func writeBinding(service: PeerService, key: MobilePeerIdentityKey) throws {
        let binding: [String: Any] = [
            "version": 1,
            "identity": ["id": Handoff.identity.id, "revision": Handoff.identity.revision],
            "descriptorDigest": Handoff.sha256(try service.descriptorJSON()),
            "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
            "transport": [
                "kind": "universal_link",
                "url": "https://\(Handoff.domain)/provider/handoff",
                "publicKey": key.publicKeyBase64URL,
            ],
        ]
        let json = try JSONSerialization.data(withJSONObject: binding, options: [.sortedKeys])
        _ = try MobilePeerServices.validateBinding(json)
        try json.write(to: try Handoff.directory().appendingPathComponent("handoff-binding.json"), options: .atomic)
    }
}
