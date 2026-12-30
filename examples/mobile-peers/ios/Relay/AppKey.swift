import ExtPeerMobile
import Foundation

/// The app's identity key, the one its peers pin: made on first use and kept in the app's own
/// container. An app that ships keeps it in the Keychain instead (`kSecAttrAccessibleAfterFirstUnlock`,
/// so a background wake can use it while the device is locked).
enum AppKey {
    static func identityKey(_ name: String) throws -> MobilePeerIdentityKey {
        let url = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("\(name).key")
        if let raw = try? Data(contentsOf: url) { return try MobilePeerIdentityKey(rawRepresentation: raw) }
        let key = MobilePeerIdentityKey()
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try key.rawPrivateKey.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        return key
    }
}
