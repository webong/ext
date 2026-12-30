@preconcurrency import CryptoKit
import Foundation

/// P-256 identity keypair used for both ECDSA-SHA256 signatures and ECDH handoffs.
/// Exported public keys use 65-byte SEC1 uncompressed format in unpadded base64url (87 chars).
public struct MobilePeerIdentityKey: Sendable {
    public let rawPrivateKey: Data
    public let signingKey: P256.Signing.PrivateKey
    public let agreementKey: P256.KeyAgreement.PrivateKey
    public let publicKeyBase64URL: String

    public init() {
        let signing = P256.Signing.PrivateKey()
        self.rawPrivateKey = signing.rawRepresentation
        self.signingKey = signing
        self.agreementKey = try! P256.KeyAgreement.PrivateKey(rawRepresentation: signing.rawRepresentation)
        self.publicKeyBase64URL = MobilePeerEncoding.base64URLEncode(signing.publicKey.x963Representation)
    }

    public init(rawRepresentation: Data) throws {
        guard rawRepresentation.count == 32 else { throw MobilePeerError.crypto }
        do {
            let signing = try P256.Signing.PrivateKey(rawRepresentation: rawRepresentation)
            let agreement = try P256.KeyAgreement.PrivateKey(rawRepresentation: rawRepresentation)
            self.rawPrivateKey = rawRepresentation
            self.signingKey = signing
            self.agreementKey = agreement
            self.publicKeyBase64URL = MobilePeerEncoding.base64URLEncode(signing.publicKey.x963Representation)
        } catch {
            throw MobilePeerError.crypto
        }
    }
}

/// Thread-safe bounded replay cache rejecting duplicate `(senderPub, nonce)` tuples.
///
/// By default it lives in memory, so it forgets what it saw when the process ends. On iOS, which
/// ends suspended apps at will, give it a file (`init(fileURL:capacity:)`): then a replayed envelope
/// is refused by the next process too, and by every process sharing the file. A file that cannot
/// be read or written refuses every envelope rather than let one through twice.
public final class NonceReplayCache: @unchecked Sendable {
    private let lock = NSLock()
    private let capacity: Int
    private let file: HandoffStateFile?
    private var entries: [String: Date] = [:]
    private var order: [String] = []

    public init(capacity: Int = 1024) {
        self.capacity = max(16, capacity)
        self.file = nil
    }

    /// A replay cache kept in `fileURL`, for example in the app's Application Support directory,
    /// or in an App Group container when an app and its extensions answer the same requests.
    public init(fileURL: URL, capacity: Int = 1024) {
        self.capacity = max(16, capacity)
        self.file = HandoffStateFile(url: fileURL)
    }

    public func checkAndInsert(senderPub: String, nonce: String, expiresAt: Date, now: Date = Date()) -> Bool {
        let key = "\(senderPub)|\(nonce)"
        if let file {
            return (try? file.update { object -> Bool in
                // Each entry is the time it expires, in seconds since 1970.
                var seen = object.compactMapValues { $0 as? Double }.filter { $0.value > now.timeIntervalSince1970 }
                if seen[key] != nil { return false }
                // Full of entries still alive: the soonest to expire go first, as in memory.
                for (old, _) in seen.sorted(by: { $0.value < $1.value }).prefix(max(0, seen.count - capacity + 1)) {
                    seen.removeValue(forKey: old)
                }
                seen[key] = expiresAt.timeIntervalSince1970
                object = seen
                return true
            }) ?? false
        }
        return lock.withLock {
            // Evict expired entries lazily.
            if entries.count >= capacity {
                let expired = entries.filter { $0.value <= now }.map(\.key)
                for k in expired { entries.removeValue(forKey: k) }
                order.removeAll { entries[$0] == nil }
            }
            if let existing = entries[key], existing > now {
                return false
            }
            while entries.count >= capacity, let oldest = order.first {
                order.removeFirst()
                entries.removeValue(forKey: oldest)
            }
            entries[key] = expiresAt
            order.append(key)
            return true
        }
    }
}

/// Outer encrypted and signed handoff envelope transported in `#ext=<base64url>`.
public struct HandoffOuterEnvelope: Codable, Equatable, Sendable {
    public let v: Int
    public let kind: String
    public let id: String
    public let nonce: String
    public let expiresAt: String
    public let callback: String?
    public let senderPub: String
    public let epk: String
    public let ciphertext: String
    public let sig: String

    public init(
        v: Int,
        kind: String,
        id: String,
        nonce: String,
        expiresAt: String,
        callback: String?,
        senderPub: String,
        epk: String,
        ciphertext: String,
        sig: String
    ) {
        self.v = v
        self.kind = kind
        self.id = id
        self.nonce = nonce
        self.expiresAt = expiresAt
        self.callback = callback
        self.senderPub = senderPub
        self.epk = epk
        self.ciphertext = ciphertext
        self.sig = sig
    }
}

/// Wire-compatible P-256 ECDH + ECDSA-SHA256 (DER) + HKDF-SHA256 + AES-256-GCM codec
/// matching `io.ext.peer.HandoffCrypto` on Android/JVM byte-for-byte.
public enum HandoffCrypto {
    public static func seal(
        kind: String,
        id: String,
        nonce: String,
        expiresAt: String,
        callback: String?,
        plaintext: Data,
        sender: MobilePeerIdentityKey,
        recipientPublicKeyBase64URL: String
    ) throws -> HandoffOuterEnvelope {
        guard let recipientData = MobilePeerEncoding.base64URLDecode(recipientPublicKeyBase64URL),
              recipientData.count == 65, recipientData[recipientData.startIndex] == 0x04 else {
            throw MobilePeerError.invalid
        }
        let recipientAgreement: P256.KeyAgreement.PublicKey
        do {
            recipientAgreement = try P256.KeyAgreement.PublicKey(x963Representation: recipientData)
        } catch {
            throw MobilePeerError.crypto
        }
        let ephemeral = P256.KeyAgreement.PrivateKey()
        let epkB64 = MobilePeerEncoding.base64URLEncode(ephemeral.publicKey.x963Representation)
        let (key, gcmNonce) = try deriveKeyAndNonce(
            privateKey: ephemeral,
            peerPublicKey: recipientAgreement,
            kind: kind,
            id: id,
            nonce: nonce,
            epkB64: epkB64,
            recipientPubB64: recipientPublicKeyBase64URL
        )
        let aad = aadBytes(
            kind: kind,
            id: id,
            nonce: nonce,
            expiresAt: expiresAt,
            callback: callback,
            epkB64: epkB64,
            senderPubB64: sender.publicKeyBase64URL
        )
        let sealed: AES.GCM.SealedBox
        do {
            sealed = try AES.GCM.seal(plaintext, using: key, nonce: gcmNonce, authenticating: aad)
        } catch {
            throw MobilePeerError.crypto
        }
        var combined = Data(sealed.ciphertext)
        combined.append(sealed.tag)
        let ciphertextB64 = MobilePeerEncoding.base64URLEncode(combined)
        let sigInput = signatureInput(aad: aad, ciphertextB64: ciphertextB64)
        let sig: P256.Signing.ECDSASignature
        do {
            sig = try sender.signingKey.signature(for: sigInput)
        } catch {
            throw MobilePeerError.crypto
        }
        return HandoffOuterEnvelope(
            v: 1,
            kind: kind,
            id: id,
            nonce: nonce,
            expiresAt: expiresAt,
            callback: callback,
            senderPub: sender.publicKeyBase64URL,
            epk: epkB64,
            ciphertext: ciphertextB64,
            sig: MobilePeerEncoding.base64URLEncode(sig.derRepresentation)
        )
    }

    public static func open(
        envelope: HandoffOuterEnvelope,
        recipient: MobilePeerIdentityKey,
        expectedSenderPublicKeyBase64URL: String? = nil,
        replayCache: NonceReplayCache? = nil,
        policy: Data? = nil
    ) throws -> Data {
        let envJSON = try JSONEncoder().encode(envelope)
        _ = try MobilePeerServices.validateHandoffOuter(envJSON, policy: policy)
        if let expected = expectedSenderPublicKeyBase64URL, expected != envelope.senderPub {
            throw MobilePeerError.mismatch
        }
        guard let senderData = MobilePeerEncoding.base64URLDecode(envelope.senderPub),
              let epkData = MobilePeerEncoding.base64URLDecode(envelope.epk),
              let combined = MobilePeerEncoding.base64URLDecode(envelope.ciphertext),
              let sigData = MobilePeerEncoding.base64URLDecode(envelope.sig),
              combined.count > 16 else {
            throw MobilePeerError.invalid
        }
        let senderSigning: P256.Signing.PublicKey
        let epkPublic: P256.KeyAgreement.PublicKey
        let signature: P256.Signing.ECDSASignature
        do {
            senderSigning = try P256.Signing.PublicKey(x963Representation: senderData)
            epkPublic = try P256.KeyAgreement.PublicKey(x963Representation: epkData)
            signature = try P256.Signing.ECDSASignature(derRepresentation: sigData)
        } catch {
            throw MobilePeerError.crypto
        }
        let aad = aadBytes(
            kind: envelope.kind,
            id: envelope.id,
            nonce: envelope.nonce,
            expiresAt: envelope.expiresAt,
            callback: envelope.callback,
            epkB64: envelope.epk,
            senderPubB64: envelope.senderPub
        )
        let sigInput = signatureInput(aad: aad, ciphertextB64: envelope.ciphertext)
        guard senderSigning.isValidSignature(signature, for: sigInput) else {
            throw MobilePeerError.denied
        }
        let (key, gcmNonce) = try deriveKeyAndNonce(
            privateKey: recipient.agreementKey,
            peerPublicKey: epkPublic,
            kind: envelope.kind,
            id: envelope.id,
            nonce: envelope.nonce,
            epkB64: envelope.epk,
            recipientPubB64: recipient.publicKeyBase64URL
        )
        let ctCount = combined.count - 16
        let ct = combined.prefix(ctCount)
        let tag = combined.suffix(16)
        let plaintext: Data
        do {
            let box = try AES.GCM.SealedBox(nonce: gcmNonce, ciphertext: ct, tag: tag)
            plaintext = try AES.GCM.open(box, using: key, authenticating: aad)
        } catch {
            throw MobilePeerError.crypto
        }
        if let replayCache {
            let expiry = ISO8601DateFormatter().date(from: envelope.expiresAt) ?? Date().addingTimeInterval(60)
            if !replayCache.checkAndInsert(senderPub: envelope.senderPub, nonce: envelope.nonce, expiresAt: expiry) {
                throw MobilePeerError.denied
            }
        }
        return plaintext
    }

    public static func encodeURL(baseURL: String, envelope: HandoffOuterEnvelope) throws -> URL {
        guard baseURL.hasPrefix("https://"),
              !baseURL.contains("?"),
              !baseURL.contains("#") else {
            throw baseURL.contains("://") ? MobilePeerError.denied : MobilePeerError.invalid
        }
        let json = try JSONEncoder().encode(envelope)
        let fragment = MobilePeerEncoding.base64URLEncode(json)
        let full = "\(baseURL)#ext=\(fragment)"
        guard let url = URL(string: full) else { throw MobilePeerError.invalid }
        return url
    }

    public static func decodeURL(_ url: URL) throws -> HandoffOuterEnvelope {
        guard url.scheme == "https", url.query == nil, let fragment = url.fragment,
              fragment.hasPrefix("ext=") else {
            if let scheme = url.scheme, scheme != "https" {
                throw MobilePeerError.denied
            }
            throw MobilePeerError.invalid
        }
        let b64 = String(fragment.dropFirst(4))
        guard let raw = MobilePeerEncoding.base64URLDecode(b64),
              let env = try? JSONDecoder().decode(HandoffOuterEnvelope.self, from: raw) else {
            throw MobilePeerError.invalid
        }
        return env
    }

    static func deriveKeyAndNonce(
        privateKey: P256.KeyAgreement.PrivateKey,
        peerPublicKey: P256.KeyAgreement.PublicKey,
        kind: String,
        id: String,
        nonce: String,
        epkB64: String,
        recipientPubB64: String
    ) throws -> (SymmetricKey, AES.GCM.Nonce) {
        let shared: SharedSecret
        do {
            shared = try privateKey.sharedSecretFromKeyAgreement(with: peerPublicKey)
        } catch {
            throw MobilePeerError.crypto
        }
        let salt = Data(nonce.utf8)
        let info = Data("ext.handoff/v1|\(kind)|\(id)|\(epkB64)|\(recipientPubB64)".utf8)
        let derived = shared.hkdfDerivedSymmetricKey(
            using: SHA256.self,
            salt: salt,
            sharedInfo: info,
            outputByteCount: 44
        )
        let bytes = derived.withUnsafeBytes { Data($0) }
        let key = SymmetricKey(data: bytes.prefix(32))
        guard let gcmNonce = try? AES.GCM.Nonce(data: bytes.suffix(12)) else {
            throw MobilePeerError.crypto
        }
        return (key, gcmNonce)
    }

    static func aadBytes(
        kind: String,
        id: String,
        nonce: String,
        expiresAt: String,
        callback: String?,
        epkB64: String,
        senderPubB64: String
    ) -> Data {
        Data("ext.handoff/v1|\(kind)|\(id)|\(nonce)|\(expiresAt)|\(callback ?? "")|\(epkB64)|\(senderPubB64)".utf8)
    }

    static func signatureInput(aad: Data, ciphertextB64: String) -> Data {
        var data = Data("ext.handoff.sig/v1|".utf8)
        data.append(aad)
        data.append(UInt8(ascii: "|"))
        data.append(Data(ciphertextB64.utf8))
        return data
    }
}
