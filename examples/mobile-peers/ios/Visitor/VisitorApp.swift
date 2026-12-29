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
            let key = try SealedCall.identityKey("visitor")
            // It can't be woken itself here: it waits while it is in front, or comes back later.
            let relay = try RelayClient.register(app: Self.app, publicKey: key.publicKeyBase64URL, pushToken: nil)
            if let earlier = try collect(relay, key: key, waiting: 0) {
                report(earlier.merging(["state": "collected"]) { $1 })
                return
            }
            let providerKey = try RelayClient.publicKey(of: Self.provider)
            let (envelope, pending) = try SealedCall.request(
                identity: Identity(id: "dev.ext.peers/echo", revision: "1"),
                contract: ContractRef(name: "example.echo", version: "v1"),
                operation: "echo",
                payload: ["text": Self.text],
                providerKey: providerKey,
                // Where an answer would go by Universal Link; here the service carries it.
                callback: "https://visitor.example/ext/answer",
                sender: key)
            try savePending(loadPending() + [pending])
            try relay.send(to: Self.provider, envelope: envelope)
            report(["state": "sent", "request": pending.id])
            if let answer = try collect(relay, key: key, waiting: 25) {
                report(answer.merging(["state": "answered"]) { $1 })
            } else {
                report(["state": "waiting", "request": pending.id])
            }
        } catch {
            report(["state": "failed", "error": "\(error)"])
        }
    }

    /// The first answer to a request this visitor left, waiting up to the given seconds for one.
    private func collect(_ relay: RelayClient, key: MobilePeerIdentityKey, waiting seconds: Int) throws -> [String: Any]? {
        for attempt in 0...seconds {
            if attempt > 0 { Thread.sleep(forTimeInterval: 1) }
            var pending = loadPending()
            var result: [String: Any]?
            for message in try relay.inbox() where message.from == Self.provider {
                for (index, p) in pending.enumerated() {
                    guard let response = try? SealedCall.open(answer: message.envelope, pending: p, key: key) else { continue }
                    pending.remove(at: index)
                    if result == nil {
                        if let error = response["error"] as? [String: Any] {
                            result = ["request": p.id, "error": error["code"] as? String ?? "invalid"]
                        } else {
                            let payload = response["payload"] as? [String: Any]
                            result = ["request": p.id, "echo": payload?["text"] as? String ?? ""]
                        }
                    }
                    break
                }
            }
            try savePending(pending)
            if let result { return result }
        }
        return nil
    }

    private var pendingFile: URL {
        support.appendingPathComponent("pending.json")
    }

    private func loadPending() -> [SealedCall.Pending] {
        guard let data = try? Data(contentsOf: pendingFile) else { return [] }
        return (try? JSONDecoder().decode([SealedCall.Pending].self, from: data)) ?? []
    }

    private func savePending(_ pending: [SealedCall.Pending]) throws {
        try FileManager.default.createDirectory(at: support, withIntermediateDirectories: true)
        try JSONEncoder().encode(Array(pending.suffix(64))).write(to: pendingFile, options: .atomic)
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
