import Foundation

/// The SDK of the service the user signed up to, as each vendor's app would embed it. It speaks to
/// `../relay-service/relay.py`, which scripts/mobile-peers-ios.sh runs on the Mac; Simulator apps reach
/// the Mac's loopback interface directly. Nothing here is Ext's: which service, and how an app
/// reaches it, are the app's choice.
struct RelayClient {
    static let base = URL(string: "http://127.0.0.1:47661/v1/")!

    struct Message {
        let from: String
        let envelope: Data
    }

    enum Failure: Error {
        case status(Int)
        case unreachable(String)
    }

    let app: String
    let secret: String

    /// Registers the app's public key and, when it can be woken, its push token. Keeps the secret
    /// the service hands out on first registration in the app's own container.
    static func register(app: String, publicKey: String, pushToken: String?) throws -> RelayClient {
        let stored = try? String(contentsOf: secretFile(app), encoding: .utf8)
        var body: [String: Any] = ["app": app, "publicKey": publicKey]
        if let pushToken { body["pushToken"] = pushToken }
        let reply = try request("POST", "register", body: body, secret: stored)
        guard let secret = reply["secret"] as? String else { throw Failure.status(0) }
        try FileManager.default.createDirectory(at: secretFile(app).deletingLastPathComponent(), withIntermediateDirectories: true)
        try secret.write(to: secretFile(app), atomically: true, encoding: .utf8)
        return RelayClient(app: app, secret: secret)
    }

    /// The client for an app that registered before, from the secret it kept.
    static func stored(app: String) -> RelayClient? {
        guard let secret = try? String(contentsOf: secretFile(app), encoding: .utf8), !secret.isEmpty else { return nil }
        return RelayClient(app: app, secret: secret)
    }

    /// Another app's public key, as the service knows it. A caller that must not trust the service
    /// with keys gets them from a directory or first-hand pairing instead (docs/peer-directory.md).
    static func publicKey(of app: String) throws -> String {
        guard let key = try request("GET", "apps/\(app)/key")["publicKey"] as? String else { throw Failure.status(0) }
        return key
    }

    /// Leaves a sealed envelope in another app's inbox; the service wakes that app if it can.
    func send(to app: String, envelope: Data) throws {
        let object = try JSONSerialization.jsonObject(with: envelope)
        _ = try Self.request("POST", "apps/\(app)/inbox", body: ["from": self.app, "envelope": object], secret: secret)
    }

    /// Takes the messages waiting in this app's inbox.
    func inbox() throws -> [Message] {
        let reply = try Self.request("GET", "apps/\(app)/inbox", secret: secret)
        return (reply["messages"] as? [[String: Any]] ?? []).compactMap { message in
            guard let from = message["from"] as? String, let envelope = message["envelope"],
                  let data = try? JSONSerialization.data(withJSONObject: envelope) else { return nil }
            return Message(from: from, envelope: data)
        }
    }

    private static func secretFile(_ app: String) -> URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("relay-secret")
    }

    private static func request(_ method: String, _ path: String, body: [String: Any]? = nil,
                                secret: String? = nil) throws -> [String: Any] {
        var request = URLRequest(url: base.appendingPathComponent(path), timeoutInterval: 5)
        request.httpMethod = method
        if let secret { request.setValue("Bearer \(secret)", forHTTPHeaderField: "Authorization") }
        if let body {
            request.httpBody = try JSONSerialization.data(withJSONObject: body)
            request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        }
        let done = DispatchSemaphore(value: 0)
        var result: Result<(Int, Data), Error> = .failure(Failure.unreachable("no reply"))
        URLSession.shared.dataTask(with: request) { data, response, error in
            if let error {
                result = .failure(Failure.unreachable("\(error.localizedDescription)"))
            } else {
                result = .success(((response as? HTTPURLResponse)?.statusCode ?? 0, data ?? Data()))
            }
            done.signal()
        }.resume()
        done.wait()
        let (status, data) = try result.get()
        guard (200..<300).contains(status) else { throw Failure.status(status) }
        return (try? JSONSerialization.jsonObject(with: data) as? [String: Any]) ?? [:]
    }
}
