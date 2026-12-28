import ExtGuest
import ExtPeer
import Foundation

/// High-level client for HTTPS Universal Link / App Link handoff RPCs.
public final class HandoffClient: @unchecked Sendable {
    public struct Pending: Sendable {
        public let id: String
        public let nonce: String
        public let providerPublicKey: String
        public let expectedDescriptorDigest: String?
        public let expiresAt: Date
    }

    public struct RequestURL: Sendable {
        public let url: URL
        public let pending: Pending
    }

    public let identityKey: MobilePeerIdentityKey
    public let callbackURL: String
    private let replayCache: NonceReplayCache
    private let lock = NSLock()
    private var pendingByID: [String: Pending] = [:]

    public init(identityKey: MobilePeerIdentityKey, callbackURL: String, replayCache: NonceReplayCache = NonceReplayCache()) {
        self.identityKey = identityKey
        self.callbackURL = callbackURL
        self.replayCache = replayCache
    }

    public func makeRequestURL(
        providerURL: String,
        providerPublicKey: String,
        targetIdentity: Identity,
        contract: ContractRef,
        operation: String,
        payload: Data = Data("null".utf8),
        expectedDescriptorDigest: String? = nil,
        lifetimeSeconds: TimeInterval = 45,
        now: Date = Date()
    ) throws -> RequestURL {
        let id = UUID().uuidString.lowercased()
        let nonce = MobilePeerEncoding.base64URLEncode(MobilePeerEncoding.randomBytes(18))
        let expiryDate = now.addingTimeInterval(min(max(lifetimeSeconds, 1), 60))
        let expiresAt = MobilePeerEncoding.rfc3339(expiryDate)
        let deadline = MobilePeerEncoding.rfc3339(expiryDate)
        let reqPayload = payload.isEmpty ? Data("null".utf8) : payload

        var targetDict: [String: Any] = [
            "identity": try JSONSerialization.jsonObject(with: JSONEncoder().encode(targetIdentity)),
            "contract": try JSONSerialization.jsonObject(with: JSONEncoder().encode(contract)),
            "operation": operation,
        ]
        if let expectedDescriptorDigest {
            targetDict["descriptorDigest"] = expectedDescriptorDigest
        }
        let payloadDict: [String: Any] = [
            "apiVersion": ExtGuest.apiVersion,
            "id": id,
            "plugin": try JSONSerialization.jsonObject(with: JSONEncoder().encode(targetIdentity)),
            "contract": try JSONSerialization.jsonObject(with: JSONEncoder().encode(contract)),
            "operation": operation,
            "deadline": deadline,
            "payload": try JSONSerialization.jsonObject(with: reqPayload, options: [.fragmentsAllowed]),
        ]
        let innerDict: [String: Any] = [
            "version": 1,
            "id": id,
            "nonce": nonce,
            "expiresAt": expiresAt,
            "caller": [
                "callback": callbackURL,
                "publicKey": identityKey.publicKeyBase64URL,
            ],
            "target": targetDict,
            "payload": payloadDict,
        ]
        let innerJSON = try JSONSerialization.data(withJSONObject: innerDict, options: [])
        let policy = try JSONSerialization.data(withJSONObject: ["now": MobilePeerEncoding.rfc3339(now)], options: [])
        _ = try MobilePeerServices.validateHandoffRequest(innerJSON, policy: policy)

        let outer = try HandoffCrypto.seal(
            kind: "request",
            id: id,
            nonce: nonce,
            expiresAt: expiresAt,
            callback: callbackURL,
            plaintext: innerJSON,
            sender: identityKey,
            recipientPublicKeyBase64URL: providerPublicKey
        )
        let url = try HandoffCrypto.encodeURL(baseURL: providerURL, envelope: outer)
        let pending = Pending(
            id: id,
            nonce: nonce,
            providerPublicKey: providerPublicKey,
            expectedDescriptorDigest: expectedDescriptorDigest,
            expiresAt: expiryDate
        )
        lock.withLock { pendingByID[id] = pending }
        return RequestURL(url: url, pending: pending)
    }

    public func receiveResponse(url: URL, now: Date = Date()) throws -> Data {
        let outer = try HandoffCrypto.decodeURL(url)
        guard outer.kind == "response" else { throw MobilePeerError.invalid }
        guard let pending = lock.withLock({ pendingByID.removeValue(forKey: outer.id) }) else {
            throw MobilePeerError.notFound
        }
        let policy = try JSONSerialization.data(withJSONObject: ["now": MobilePeerEncoding.rfc3339(now)], options: [])
        let plaintext = try HandoffCrypto.open(
            envelope: outer,
            recipient: identityKey,
            expectedSenderPublicKeyBase64URL: pending.providerPublicKey,
            replayCache: replayCache,
            policy: policy
        )
        let validated = try MobilePeerServices.validateHandoffResponse(
            plaintext,
            requestID: pending.id,
            nonce: pending.nonce,
            expectedDescriptorDigest: pending.expectedDescriptorDigest,
            policy: policy
        )
        guard let obj = try JSONSerialization.jsonObject(with: validated) as? [String: Any],
              let wireResp = obj["payload"] as? [String: Any] else {
            throw MobilePeerError.invalid
        }
        if let errObj = wireResp["error"] {
            let errData = try JSONSerialization.data(withJSONObject: errObj, options: [])
            throw try JSONDecoder().decode(RemoteError.self, from: errData)
        }
        if let payloadObj = wireResp["payload"] {
            return try JSONSerialization.data(withJSONObject: payloadObj, options: [.fragmentsAllowed])
        }
        return Data("null".utf8)
    }
}

/// High-level provider handler for incoming HTTPS Universal Link / App Link handoff requests.
public final class HandoffResponder: Sendable {
    public struct CallerContext: Sendable {
        public let callbackURL: String
        public let publicKeyBase64URL: String
        public let id: String
        public let nonce: String
        public let operation: String
        public let contract: ContractRef
    }

    public let identityKey: MobilePeerIdentityKey
    private let replayCache: NonceReplayCache

    public init(identityKey: MobilePeerIdentityKey, replayCache: NonceReplayCache = NonceReplayCache()) {
        self.identityKey = identityKey
        self.replayCache = replayCache
    }

    public func handleRequest(
        url: URL,
        service: PeerService,
        authorizeCaller: @Sendable (CallerContext) async throws -> Void,
        lifetimeSeconds: TimeInterval = 45,
        now: Date = Date()
    ) async throws -> URL {
        let outer = try HandoffCrypto.decodeURL(url)
        guard outer.kind == "request" else { throw MobilePeerError.invalid }
        let policy = try JSONSerialization.data(withJSONObject: ["now": MobilePeerEncoding.rfc3339(now)], options: [])
        let plaintext = try HandoffCrypto.open(
            envelope: outer,
            recipient: identityKey,
            replayCache: replayCache,
            policy: policy
        )
        let descJSON = try service.descriptorJSON()
        let validated = try MobilePeerServices.validateHandoffRequest(plaintext, descriptor: descJSON, policy: policy)
        guard let obj = try JSONSerialization.jsonObject(with: validated) as? [String: Any],
              let id = obj["id"] as? String,
              let nonce = obj["nonce"] as? String,
              let caller = obj["caller"] as? [String: Any],
              let callerCB = caller["callback"] as? String,
              let callerPub = caller["publicKey"] as? String,
              let target = obj["target"] as? [String: Any],
              let operation = target["operation"] as? String,
              let contractObj = target["contract"] as? [String: Any],
              let payloadObj = obj["payload"] else {
            throw MobilePeerError.invalid
        }
        guard callerCB == outer.callback, callerPub == outer.senderPub, id == outer.id, nonce == outer.nonce else {
            throw MobilePeerError.mismatch
        }
        let contractData = try JSONSerialization.data(withJSONObject: contractObj, options: [])
        let contract = try JSONDecoder().decode(ContractRef.self, from: contractData)
        let ctx = CallerContext(
            callbackURL: callerCB,
            publicKeyBase64URL: callerPub,
            id: id,
            nonce: nonce,
            operation: operation,
            contract: contract
        )
        try await authorizeCaller(ctx)

        let wireReq = try JSONSerialization.data(withJSONObject: payloadObj, options: [])
        let wireRespData = try await service.invoke(wireReq)
        let wireRespObj = try JSONSerialization.jsonObject(with: wireRespData)
        let descDigest = MobilePeerEncoding.sha256Hex(descJSON)
        let expiryDate = now.addingTimeInterval(min(max(lifetimeSeconds, 1), 60))
        let expiresAt = MobilePeerEncoding.rfc3339(expiryDate)

        let respDict: [String: Any] = [
            "version": 1,
            "id": id,
            "nonce": nonce,
            "expiresAt": expiresAt,
            "provider": [
                "identity": try JSONSerialization.jsonObject(with: JSONEncoder().encode(service.descriptor.identity)),
                "descriptorDigest": descDigest,
            ],
            "payload": wireRespObj,
        ]
        let respJSON = try JSONSerialization.data(withJSONObject: respDict, options: [])
        _ = try MobilePeerServices.validateHandoffResponse(
            respJSON,
            requestID: id,
            nonce: nonce,
            expectedDescriptorDigest: descDigest,
            policy: policy
        )
        let responseOuter = try HandoffCrypto.seal(
            kind: "response",
            id: id,
            nonce: nonce,
            expiresAt: expiresAt,
            callback: nil,
            plaintext: respJSON,
            sender: identityKey,
            recipientPublicKeyBase64URL: callerPub
        )
        return try HandoffCrypto.encodeURL(baseURL: callerCB, envelope: responseOuter)
    }
}
