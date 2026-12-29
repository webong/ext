import ExtGuest
import ExtPeer
import ExtPeerMobile
import SwiftUI
import UIKit

@main
struct ProviderApp: App {
    @UIApplicationDelegateAdaptor(Provider.self) private var provider

    var body: some Scene {
        WindowGroup { Text("Ext echo provider").padding() }
    }
}

/// Serves example.echo/v1 to the team's other apps over a socket in the App Group, and records its
/// binding in the App Group's ledger so they can find it.
///
/// iOS suspends an app a few seconds after it leaves the screen. Asked for more, it allows a short
/// background task; when that runs out the provider stops listening and says so, rather than
/// leave a socket that accepts nothing. The binding stays in the ledger: it records where the
/// provider serves when it runs, not that it is running.
final class Provider: NSObject, UIApplicationDelegate {
    private var server: AppGroupSocketServer?
    private var task: UIBackgroundTaskIdentifier = .invalid

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        let center = NotificationCenter.default
        center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] _ in
            self?.keepServingBriefly(application)
        }
        center.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) { [weak self] _ in
            self?.serve()
        }
        serve()
        return true
    }

    private func serve() {
        guard server == nil else { return }
        do {
            let service = try PeerService(
                descriptor: Descriptor(identity: EchoPeer.identity, contracts: [EchoPeer.contract]),
                // The socket admits only this user's processes that hold the App Group; a provider
                // with per-app policy checks it here.
                authorize: { _ in },
                handler: { call in call.payload })
            let server = try AppGroupSocketServer(baseDirectory: try EchoPeer.socketBase(), service: service)
            server.start()
            self.server = server
            let binding: [String: Any] = [
                "version": 1,
                "identity": ["id": EchoPeer.identity.id, "revision": EchoPeer.identity.revision],
                "descriptorDigest": EchoPeer.sha256(try service.descriptorJSON()),
                "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
                "transport": [
                    "kind": "ios_app_group",
                    "groupId": EchoPeer.groupId,
                    "socketRelDir": EchoPeer.socketRelDir,
                    "ledgerRelPath": EchoPeer.ledgerRelPath,
                ],
            ]
            let data = try JSONSerialization.data(withJSONObject: binding)
            _ = try MobilePeerServices.validateBinding(data)
            let ledger = try EchoPeer.ledger()
            defer { ledger.close() }
            try ledger.save(id: EchoPeer.bindingId, bindingJSON: data)
            EchoPeer.report("provider", ["state": "serving", "socket": server.socketPath])
        } catch {
            EchoPeer.report("provider", ["state": "failed", "error": "\(error)"])
        }
    }

    private func keepServingBriefly(_ application: UIApplication) {
        guard server != nil, task == .invalid else { return }
        task = application.beginBackgroundTask(withName: "ext-peers-serve") { [weak self] in
            guard let self else { return }
            self.server?.stop()
            self.server = nil
            EchoPeer.report("provider", ["state": "stopped", "reason": "background time ran out"])
            application.endBackgroundTask(self.task)
            self.task = .invalid
        }
        EchoPeer.report("provider", ["state": "background"])
    }
}
