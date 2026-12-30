import CryptoKit
import ExtGuest
import ExtPeer
import ExtPeerMobile
import Foundation

/// An `ext.io.pc/v1` call carried by someone else, for apps that share nothing on the device: the
/// request and the answer are Ext handoff envelopes (P-256 ECDH + HKDF-SHA256 + AES-256-GCM, signed
/// with ECDSA), the ones a Universal Link handoff carries, so whoever holds them in between sees
/// only ciphertext and can neither read nor change them.
///
/// The engine bounds an envelope's lifetime to five minutes (`handoff.outer.validate`), so a
/// provider must be woken, and its answer collected, within that.
enum SealedCall {
    static let lifetime: TimeInterval = 290

    /// What the caller keeps until the answer comes: enough to open it and to know it is the answer
    /// to this request from this provider. Kept in a file, since iOS may end the caller meanwhile.
    struct Pending: Codable {
        let id: String
        let nonce: String
        let providerKey: String
    }

    /// Seals a request to the provider's key.
    static func request(identity: Identity, contract: ContractRef, operation: String, payload: Any,
                        providerKey: String, callback: String, sender: MobilePeerIdentityKey,
                        now: Date = Date()) throws -> (envelope: Data, pending: Pending) {
        let id = UUID().uuidString.lowercased()
        let nonce = base64URL(Data((0..<18).map { _ in UInt8.random(in: 0...255) }))
        let expiresAt = rfc3339(now.addingTimeInterval(lifetime))
        let identityObject = ["id": identity.id, "revision": identity.revision]
        let contractObject = ["name": contract.name, "version": contract.version]
        let inner: [String: Any] = [
            "version": 1, "id": id, "nonce": nonce, "expiresAt": expiresAt,
            "caller": ["callback": callback, "publicKey": sender.publicKeyBase64URL],
            "target": ["identity": identityObject, "contract": contractObject, "operation": operation],
            "payload": [
                "apiVersion": ExtGuest.apiVersion, "id": id, "plugin": identityObject,
                "contract": contractObject, "operation": operation, "deadline": expiresAt, "payload": payload,
            ],
        ]
        let innerJSON = try JSONSerialization.data(withJSONObject: inner)
        _ = try MobilePeerServices.validateHandoffRequest(innerJSON, policy: policy(now))
        let outer = try HandoffCrypto.seal(kind: "request", id: id, nonce: nonce, expiresAt: expiresAt,
                                           callback: callback, plaintext: innerJSON, sender: sender,
                                           recipientPublicKeyBase64URL: providerKey)
        return (try JSONEncoder().encode(outer), Pending(id: id, nonce: nonce, providerKey: providerKey))
    }

    /// The provider's side: opens a request, checks it against the service's descriptor, admits
    /// the caller, runs it through the same service a socket call would reach, and seals the
    /// answer to the caller's key.
    static func answer(_ envelope: Data, service: PeerService, key: MobilePeerIdentityKey, seen: SeenRequests,
                       admit: (_ callerKey: String) throws -> Void, now: Date = Date()) async throws -> Data {
        let outer = try JSONDecoder().decode(HandoffOuterEnvelope.self, from: envelope)
        guard outer.kind == "request" else { throw MobilePeerError.invalid }
        let plaintext = try HandoffCrypto.open(envelope: outer, recipient: key, policy: policy(now))
        let descriptor = try service.descriptorJSON()
        let validated = try MobilePeerServices.validateHandoffRequest(plaintext, descriptor: descriptor, policy: policy(now))
        guard let request = try JSONSerialization.jsonObject(with: validated) as? [String: Any],
              let caller = request["caller"] as? [String: Any], let callerKey = caller["publicKey"] as? String,
              let payload = request["payload"], callerKey == outer.senderPub,
              request["id"] as? String == outer.id, request["nonce"] as? String == outer.nonce else {
            throw MobilePeerError.mismatch
        }
        // Who signed it is the caller's key, which the provider admits or not.
        try admit(callerKey)
        try seen.insert(sender: callerKey, nonce: outer.nonce, until: now.addingTimeInterval(lifetime + 60))
        let response = try await service.invoke(try JSONSerialization.data(withJSONObject: payload))
        let expiresAt = rfc3339(now.addingTimeInterval(lifetime))
        let answer: [String: Any] = [
            "version": 1, "id": outer.id, "nonce": outer.nonce, "expiresAt": expiresAt,
            "provider": [
                "identity": ["id": service.descriptor.identity.id, "revision": service.descriptor.identity.revision],
                "descriptorDigest": sha256(descriptor),
            ],
            "payload": try JSONSerialization.jsonObject(with: response),
        ]
        let answerJSON = try JSONSerialization.data(withJSONObject: answer)
        _ = try MobilePeerServices.validateHandoffResponse(answerJSON, requestID: outer.id, nonce: outer.nonce, policy: policy(now))
        let sealed = try HandoffCrypto.seal(kind: "response", id: outer.id, nonce: outer.nonce, expiresAt: expiresAt,
                                            callback: nil, plaintext: answerJSON, sender: key,
                                            recipientPublicKeyBase64URL: callerKey)
        return try JSONEncoder().encode(sealed)
    }

    /// The caller's side: the `ext.io.pc/v1` response inside an answer, if the answer is to the
    /// given request and was sealed by the provider it was sent to.
    static func open(answer envelope: Data, pending: Pending, key: MobilePeerIdentityKey,
                     now: Date = Date()) throws -> [String: Any] {
        let outer = try JSONDecoder().decode(HandoffOuterEnvelope.self, from: envelope)
        guard outer.kind == "response", outer.id == pending.id else { throw MobilePeerError.mismatch }
        let plaintext = try HandoffCrypto.open(envelope: outer, recipient: key,
                                               expectedSenderPublicKeyBase64URL: pending.providerKey, policy: policy(now))
        let validated = try MobilePeerServices.validateHandoffResponse(plaintext, requestID: pending.id,
                                                                       nonce: pending.nonce, policy: policy(now))
        guard let answer = try JSONSerialization.jsonObject(with: validated) as? [String: Any],
              let response = answer["payload"] as? [String: Any] else { throw MobilePeerError.invalid }
        return response
    }

    /// The app's identity key, made on first use and kept in its own container. An app shipping
    /// this keeps it in the Keychain.
    static func identityKey(_ name: String) throws -> MobilePeerIdentityKey {
        let url = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("\(name).key")
        if let raw = try? Data(contentsOf: url) { return try MobilePeerIdentityKey(rawRepresentation: raw) }
        let key = MobilePeerIdentityKey()
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try key.rawPrivateKey.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
        return key
    }

    private static func policy(_ now: Date) -> Data {
        try! JSONSerialization.data(withJSONObject: ["maxLifetimeMilliseconds": 300_000, "now": rfc3339(now)])
    }

    static func rfc3339(_ date: Date) -> String {
        let formatter = ISO8601DateFormatter()
        formatter.formatOptions = [.withInternetDateTime]
        formatter.timeZone = TimeZone(secondsFromGMT: 0)
        return formatter.string(from: date)
    }

    static func sha256(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private static func base64URL(_ data: Data) -> String {
        data.base64EncodedString().replacingOccurrences(of: "+", with: "-")
            .replacingOccurrences(of: "/", with: "_").replacingOccurrences(of: "=", with: "")
    }
}

/// The requests a provider has answered, until they expire, so one delivered twice is refused.
/// Kept in a file: a provider woken twice is two processes as often as not.
final class SeenRequests {
    private let url: URL

    init(name: String) {
        url = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("\(name).seen.json")
    }

    func insert(sender: String, nonce: String, until: Date) throws {
        let now = Date().timeIntervalSince1970
        var seen = ((try? JSONSerialization.jsonObject(with: Data(contentsOf: url))) as? [String: Double] ?? [:])
            .filter { $0.value > now }
        let entry = "\(sender) \(nonce)"
        guard seen[entry] == nil else { throw MobilePeerError.denied }
        seen[entry] = until.timeIntervalSince1970
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try JSONSerialization.data(withJSONObject: seen).write(to: url, options: .atomic)
    }
}
