import ExtGuest
import ExtPeerMobile
import Foundation
import SwiftUI
import UIKit

@main
struct VisitorApp: App {
    @UIApplicationDelegateAdaptor(Visitor.self) private var visitor

    var body: some Scene {
        WindowGroup { Text("Ext echo visitor").padding() }
    }
}

/// An app of another vendor that wants the echo provider's `example.echo/v1`. It shares no App
/// Group with the provider, so nothing on the device connects them; what they have in common is
/// a service the user signed up to (`RelayClient`). Each time the visitor comes to the front it:
///
/// 1. collects answers to requests it left on an earlier visit;
/// 2. seals a request to the provider's key and leaves it in the provider's inbox at the service,
///    which wakes the provider with a push;
/// 3. waits a little while for the answer to come back to its own inbox, and opens it.
///
/// The answer comes when the provider has been woken and has answered, seconds later at best, so
/// a visitor that can't wait collects it on a later visit instead, within the envelope's life.
final class Visitor: NSObject, UIApplicationDelegate {
    static let app = "dev.other.visitor"
    static let provider = "dev.ext.peers.provider"
    static let text = "hello from another vendor"

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        // Once per visit: a cold launch and each return to the front both make the app active.
        NotificationCenter.default.addObserver(forName: UIApplication.didBecomeActiveNotification,
                                               object: nil, queue: .main) { _ in
            DispatchQueue.global().async { self.visit() }
        }
        return true
    }

    private func visit() {
        do {
            let key = try AppKey.identityKey("visitor")
            // What it waits for is kept in files, so the process that collects an answer need not be
            // the one that asked: iOS may end the visitor in between.
            let client = HandoffClient(
                identityKey: key,
                // Where an answer would go by Universal Link; here the service carries it.
                callbackURL: "https://visitor.example/ext/answer",
                replayCache: NonceReplayCache(fileURL: support.appendingPathComponent("answers.seen.json")),
                pendingFileURL: support.appendingPathComponent("pending.json"))
            // It can't be woken itself here: it waits while it is in front, or comes back later.
            let relay = try RelayClient.register(app: Self.app, publicKey: key.publicKeyBase64URL, pushToken: nil)
            if let earlier = try collect(relay, client: client, waiting: 0) {
                report(earlier.merging(["state": "collected"]) { $1 })
                return
            }
            let sealed = try client.makeSealedRequest(
                providerPublicKey: try RelayClient.publicKey(of: Self.provider),
                targetIdentity: Identity(id: "dev.ext.peers/echo", revision: "1"),
                contract: ContractRef(name: "example.echo", version: "v1"),
                operation: "echo",
                payload: try JSONSerialization.data(withJSONObject: ["text": Self.text]))
            try relay.send(to: Self.provider, envelope: sealed.envelope)
            report(["state": "sent", "request": sealed.pending.id])
            if let answer = try collect(relay, client: client, waiting: 25) {
                report(answer.merging(["state": "answered"]) { $1 })
            } else {
                report(["state": "waiting", "request": sealed.pending.id])
            }
        } catch {
            report(["state": "failed", "error": "\(error)"])
        }
    }

    /// The first answer to a request this visitor left, waiting up to the given seconds for one.
    /// An envelope the client cannot open as an answer to one of its requests is dropped.
    private func collect(_ relay: RelayClient, client: HandoffClient, waiting seconds: Int) throws -> [String: Any]? {
        for attempt in 0...seconds {
            if attempt > 0 { Thread.sleep(forTimeInterval: 1) }
            guard !(try client.pending()).isEmpty else { return nil }
            var result: [String: Any]?
            for message in try relay.inbox() where message.from == Self.provider {
                do {
                    let reply = try client.receiveSealedResponse(message.envelope)
                    let payload = try JSONSerialization.jsonObject(with: reply, options: [.fragmentsAllowed]) as? [String: Any]
                    result = result ?? ["echo": payload?["text"] as? String ?? ""]
                } catch let error as RemoteError {
                    result = result ?? ["error": error.code]
                } catch {
                    continue
                }
            }
            if let result { return result }
        }
        return nil
    }

    private var support: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    }

    /// The visitor's state, for scripts/mobile-peers-ios.sh to read from its data container.
    private func report(_ state: [String: Any]) {
        let dir = support.appendingPathComponent("status")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        var record = state
        record["at"] = ISO8601DateFormatter().string(from: Date())
        if let data = try? JSONSerialization.data(withJSONObject: record, options: [.sortedKeys]) {
            try? data.write(to: dir.appendingPathComponent("visitor.json"), options: .atomic)
        }
        print("ext-peers visitor: \(record)")
    }
}
