import CryptoKit
import ExtGuest
import ExtPeerMobile
import Foundation

/// What the provider and caller share: the App Group, the contract, and where to find each other.
enum EchoPeer {
    static let groupId = "group.dev.ext.peers"
    static let socketRelDir = "ep"
    static let ledgerRelPath = "peers/ledger"
    static let bindingId = "dev.ext.peers.echo"
    static let identity = Identity(id: "dev.ext.peers/echo", revision: "1")
    static let contract = Contract(name: "example.echo", version: "v1", operations: [Operation(name: "echo")])

    static func container() throws -> URL {
        // Nil when the app's signature does not carry the App Group entitlement.
        guard let url = FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: groupId) else {
            throw MobilePeerError.denied
        }
        return url
    }

    /// Where servers listen. A device's container leaves room under Darwin's 104-byte socket path
    /// limit; the Simulator's sits under the host's home directory and does not, so there the
    /// sockets go to a short directory outside it. Both apps compute the same place.
    static func socketBase() throws -> String {
        let inContainer = try container().appendingPathComponent(socketRelDir).path
        // A server binds <base>/<8 hex>/s.
        if inContainer.utf8.count + "/00000000/s".utf8.count < AppGroupSocketServer.darwinMaxSunPath {
            return inContainer
        }
        #if targetEnvironment(simulator)
        return "/tmp/ext-\(socketRelDir)-\(sha256(Data(groupId.utf8)).prefix(8))"
        #else
        throw MobilePeerError.invalid
        #endif
    }

    /// The bindings both apps read and the provider writes. Files in the App Group outlive either
    /// process, so this works whether or not the provider is running.
    static func ledger() throws -> AppGroupLedger {
        let url = try container().appendingPathComponent(ledgerRelPath)
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        return try AppGroupLedger(path: url.path)
    }

    /// Each app's state, for scripts/mobile-peers-ios.sh to read from the App Group.
    static func report(_ app: String, _ state: [String: Any]) {
        guard let dir = try? container().appendingPathComponent("status") else { return }
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        var record = state
        record["at"] = ISO8601DateFormatter().string(from: Date())
        if let data = try? JSONSerialization.data(withJSONObject: record, options: [.sortedKeys]) {
            try? data.write(to: dir.appendingPathComponent("\(app).json"), options: .atomic)
        }
        print("ext-peers \(app): \(record)")
    }

    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }
}
