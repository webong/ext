import CryptoKit
import ExtGuest
import ExtPeerMobile
import Foundation

/// What the provider and caller share: the contract, the domain, and how each keeps its state. They
/// share no storage: each app reaches the other only through links on the developer's domain.
enum Handoff {
    static let identity = Identity(id: "dev.ext.handoff/echo", revision: "1")
    static let contract = Contract(name: "example.echo", version: "v1", operations: [Operation(name: "echo")])

    /// The developer's domain, from the EXT_HANDOFF_DOMAIN build setting through Info.plist. The
    /// Associated Domains entitlement claims the same one.
    static var domain: String {
        Bundle.main.object(forInfoDictionaryKey: "ExtHandoffDomain") as? String ?? ""
    }

    static func directory() throws -> URL {
        let url = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
                                              appropriateFor: nil, create: true)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    /// The app's handoff key, made on first run and kept in its own files. Its public half is what
    /// the other app pins; an app shipping this keeps it in the Keychain.
    static func identityKey() throws -> MobilePeerIdentityKey {
        let file = try directory().appendingPathComponent("handoff-key")
        if let raw = try? Data(contentsOf: file) { return try MobilePeerIdentityKey(rawRepresentation: raw) }
        let key = MobilePeerIdentityKey()
        try key.rawPrivateKey.write(to: file, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        return key
    }

    /// Each app's state, for scripts/mobile-peers-handoff-ios.sh to read from its data container.
    static func report(_ app: String, _ state: [String: Any]) {
        guard let dir = try? directory().appendingPathComponent("status") else { return }
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        var record = state
        record["at"] = ISO8601DateFormatter().string(from: Date())
        if let data = try? JSONSerialization.data(withJSONObject: record, options: [.sortedKeys]) {
            try? data.write(to: dir.appendingPathComponent("\(app).json"), options: .atomic)
        }
        print("ext-handoff \(app): \(record)")
    }

    static func code(_ error: Error) -> String {
        if let e = error as? MobilePeerError { return "\(e)" }
        return String(describing: error)
    }

    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }
}
