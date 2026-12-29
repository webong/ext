import ExtGuest
import ExtPeerMobile
import SwiftUI
import UIKit

@main
struct CallerApp: App {
    @UIApplicationDelegateAdaptor(Caller.self) private var caller

    var body: some Scene {
        WindowGroup { Text("Ext echo caller").padding() }
    }
}

/// Finds the echo provider through the App Group's ledger and calls it, each time it comes to the
/// front: select a binding, find the provider's socket from it, check the descriptor against the
/// binding's digest, then call.
final class Caller: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        NotificationCenter.default.addObserver(forName: UIApplication.willEnterForegroundNotification,
                                               object: nil, queue: .main) { [weak self] _ in self?.attempt() }
        attempt()
        return true
    }

    private func attempt() {
        DispatchQueue.global().async { self.call() }
    }

    private func call() {
        var state: [String: Any] = [:]
        do {
            let ledger = try EchoPeer.ledger()
            defer { ledger.close() }
            state["bindings"] = try ledger.listBindings().count
            let requirement = try JSONSerialization.data(withJSONObject: [
                "contract": ["name": "example.echo", "version": "v1"],
                "operation": "echo",
            ])
            // Fails closed: not_found, denied or ambiguous, never a guess.
            let chosen = try MobilePeerResolver(ledger: ledger).resolve(requirement: requirement)
            guard let binding = try JSONSerialization.jsonObject(with: chosen) as? [String: Any],
                  let transport = binding["transport"] as? [String: Any],
                  transport["groupId"] as? String == EchoPeer.groupId,
                  let digest = binding["descriptorDigest"] as? String else {
                throw MobilePeerError.invalid
            }
            let sockets = AppGroupSocketClient.sockets(in: try EchoPeer.socketBase())
            state["sockets"] = sockets.count
            var lastError: Error = MobilePeerError.notFound
            for socket in sockets {
                do {
                    let descriptor = try AppGroupSocketClient.descriptor(socketPath: socket, timeout: 3)
                    guard EchoPeer.sha256(descriptor) == digest else { throw MobilePeerError.mismatch }
                    let request = try JSONSerialization.data(withJSONObject: [
                        "apiVersion": ExtGuest.apiVersion,
                        "id": UUID().uuidString,
                        "plugin": ["id": EchoPeer.identity.id, "revision": EchoPeer.identity.revision],
                        "contract": ["name": "example.echo", "version": "v1"],
                        "operation": "echo",
                        "deadline": ISO8601DateFormatter().string(from: Date().addingTimeInterval(10)),
                        "payload": ["text": "hello from the caller"],
                    ])
                    let response = try AppGroupSocketClient.call(socketPath: socket, request: request, timeout: 3)
                    let reply = try JSONSerialization.jsonObject(with: response) as? [String: Any]
                    let payload = reply?["payload"] as? [String: Any]
                    state["state"] = "answered"
                    state["echo"] = payload?["text"] as? String ?? ""
                    EchoPeer.report("caller", state)
                    return
                } catch {
                    lastError = error
                }
            }
            state["state"] = "unreachable"
            state["error"] = "\(lastError)"
        } catch {
            state["state"] = "failed"
            state["error"] = "\(error)"
        }
        EchoPeer.report("caller", state)
    }
}
