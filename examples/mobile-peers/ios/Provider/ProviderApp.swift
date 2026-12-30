import ExtGuest
import ExtPeer
import ExtPeerMobile
import SwiftUI
import UIKit
import UserNotifications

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
///
/// It also takes calls from apps of other vendors, which share nothing with it on the device.
/// They reach it through a service the user signed up to (`RelayClient`): the provider registers
/// its key and push token there, a caller leaves a request sealed to that key in the provider's
/// inbox, and the service wakes the provider with a push. Woken, the provider answers its inbox
/// (`HandoffResponder.handleSealedRequest`) through the same service, within the ~30 seconds a
/// wake allows.
final class Provider: NSObject, UIApplicationDelegate {
    nonisolated static let app = "dev.ext.peers.provider"
    private var service: PeerService?
    private var server: AppGroupSocketServer?
    private var task: UIBackgroundTaskIdentifier = .invalid
    /// The requests it has answered, kept in a file: a provider woken twice is two processes as
    /// often as not, and a request delivered twice must be answered once.
    private let seen = NonceReplayCache(fileURL: FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("requests.seen.json"))

    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions options: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        let center = NotificationCenter.default
        center.addObserver(forName: UIApplication.didEnterBackgroundNotification, object: nil, queue: .main) { [weak self] _ in
            self?.keepServingBriefly(application)
        }
        center.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil, queue: .main) { [weak self] _ in
            self?.serve()
        }
        // Yields the token the service pushes to. On the Simulator it needs only aps-environment in
        // the app's ad hoc signature; on a device, a team that has push.
        application.registerForRemoteNotifications()
        // Provisional authorization is granted without asking. The Simulator delivers `simctl push`
        // only to an app that may show notifications.
        UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .provisional]) { _, _ in }
        serve()
        return true
    }

    func application(_ application: UIApplication, didRegisterForRemoteNotificationsWithDeviceToken token: Data) {
        let hex = token.map { String(format: "%02x", $0) }.joined()
        DispatchQueue.global().async {
            do {
                _ = try RelayClient.register(app: Self.app, publicKey: try AppKey.identityKey("provider").publicKeyBase64URL,
                                             pushToken: hex)
                EchoPeer.report("provider-relay", ["state": "registered"])
            } catch {
                EchoPeer.report("provider-relay", ["state": "failed", "error": "\(error)"])
            }
        }
    }

    func application(_ application: UIApplication, didFailToRegisterForRemoteNotificationsWithError error: Error) {
        EchoPeer.report("provider-relay", ["state": "no-push", "error": "\(error)"])
    }

    /// A push with `content-available: 1`, from APNs on a device. It carries no request; it only
    /// says "look in your inbox".
    func application(_ application: UIApplication, didReceiveRemoteNotification userInfo: [AnyHashable: Any],
                     fetchCompletionHandler completion: @escaping (UIBackgroundFetchResult) -> Void) {
        answerInbox(woken: "push", completion: completion)
    }

    /// A background fetch. The Simulator delivers `simctl push` of a `content-available`
    /// notification this way (CoreSimulatorBridge launches the app with event_type
    /// background_fetch), and iOS on a device runs one now and then on its own schedule; either
    /// way it is a chance to answer what waits.
    func application(_ application: UIApplication,
                     performFetchWithCompletionHandler completion: @escaping (UIBackgroundFetchResult) -> Void) {
        answerInbox(woken: "fetch", completion: completion)
    }

    /// Answers each request waiting in the inbox and leaves the sealed answer in its caller's
    /// inbox, then tells iOS the work is done so it can suspend the app again.
    private func answerInbox(woken: String, completion: @escaping (UIBackgroundFetchResult) -> Void) {
        guard let service = try? echoService() else {
            completion(.failed)
            return
        }
        Task.detached { [seen] in
            var answered = 0
            var failure: String?
            do {
                let responder = HandoffResponder(identityKey: try AppKey.identityKey("provider"), replayCache: seen)
                guard let relay = RelayClient.stored(app: Self.app) else { throw RelayClient.Failure.status(403) }
                for message in try relay.inbox() {
                    do {
                        let answer = try await responder.handleSealedRequest(message.envelope, service: service,
                                                                             authorizeCaller: { _ in
                            // A provider admits the caller keys the user approved. The example
                            // admits any, and the caller is whoever signed the request.
                        })
                        try relay.send(to: message.from, envelope: answer.envelope)
                        answered += 1
                    } catch {
                        failure = "\(error)"
                    }
                }
            } catch {
                failure = "\(error)"
            }
            var state: [String: Any] = ["state": "woken", "by": woken, "answered": answered]
            if let failure { state["error"] = failure }
            EchoPeer.report("provider-wake", state)
            completion(answered > 0 ? .newData : (failure == nil ? .noData : .failed))
        }
    }

    private func echoService() throws -> PeerService {
        if let service { return service }
        let service = try PeerService(
            descriptor: Descriptor(identity: EchoPeer.identity, contracts: [EchoPeer.contract]),
            // The socket admits only this user's processes that hold the App Group; a sealed
            // call's caller is admitted by its key (answerInbox). A provider with per-app policy
            // checks the call here as well.
            authorize: { _ in },
            handler: { call in call.payload })
        self.service = service
        return service
    }

    private func serve() {
        guard server == nil else { return }
        do {
            let service = try echoService()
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
