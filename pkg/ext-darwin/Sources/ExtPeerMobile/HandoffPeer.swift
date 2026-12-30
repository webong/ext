import ExtGuest
import ExtPeer
import Foundation

/// The longest a sealed call's envelope may live: the engine refuses one that lives longer than
/// five minutes (`handoff.outer.validate`), less a margin for the clocks of the two devices.
public let handoffSealedMaximumLifetime: TimeInterval = 290

/// The longest a Universal Link or App Link handoff's envelope may live: it is in flight only
/// while one app opens the other.
public let handoffLinkMaximumLifetime: TimeInterval = 60

/// Client for handoff RPCs: by HTTPS Universal Link or App Link (`makeRequestURL`), or as a sealed
/// call that anything may carry, such as a service the user signed up to that holds the request
/// for a provider that is not running and wakes it with a push (`makeSealedRequest`).
///
/// A sealed call's answer may come long after the request, to a process iOS has started again
/// since. Give the client a `pendingFileURL` and a replay cache with a file, and the answer can be
/// opened by whichever process of the app collects it.
public final class HandoffClient: @unchecked Sendable {
    public struct Pending: Sendable, Equatable {
        public let id: String
        public let nonce: String
        public let providerPublicKey: String
        public let expectedDescriptorDigest: String?
        /// When the request expires: the provider must have answered by then.
        public let expiresAt: Date
        /// When the client stops waiting for the answer: the request's expiry plus the longest the
        /// answer may live.
        public let answerBy: Date
    }

    public struct RequestURL: Sendable {
        public let url: URL
        public let pending: Pending
    }

    /// A sealed request: `envelope` is the JSON of a handoff envelope, for whatever carries it to
    /// the provider.
    public struct SealedRequest: Sendable {
        public let envelope: Data
        public let pending: Pending
    }

    public let identityKey: MobilePeerIdentityKey
    public let callbackURL: String
    private let replayCache: NonceReplayCache
    private let file: HandoffStateFile?
    private let lock = NSLock()
    private var pendingByID: [String: Pending] = [:]

    /// - Parameter pendingFileURL: where the requests waiting for an answer are kept, so that one
    ///   made by a process that has since ended can still be answered. `nil` keeps them in memory.
    public init(identityKey: MobilePeerIdentityKey, callbackURL: String,
                replayCache: NonceReplayCache = NonceReplayCache(), pendingFileURL: URL? = nil) {
        self.identityKey = identityKey
        self.callbackURL = callbackURL
        self.replayCache = replayCache
        self.file = pendingFileURL.map(HandoffStateFile.init(url:))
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
        let (outer, pending) = try seal(
            providerPublicKey: providerPublicKey, targetIdentity: targetIdentity, contract: contract,
            operation: operation, payload: payload, expectedDescriptorDigest: expectedDescriptorDigest,
            lifetime: min(max(lifetimeSeconds, 1), handoffLinkMaximumLifetime),
            answerLifetime: handoffLinkMaximumLifetime, now: now)
        let url = try HandoffCrypto.encodeURL(baseURL: providerURL, envelope: outer)
        try keep(pending, now: now)
        return RequestURL(url: url, pending: pending)
    }

    /// Seals a request to the provider's key, to be carried by anything: the carrier sees only
    /// ciphertext and can neither read nor change it. The answer comes back to `callbackURL`, which
    /// for a sealed call names where the carrier leaves it, such as the caller's inbox.
    public func makeSealedRequest(
        providerPublicKey: String,
        targetIdentity: Identity,
        contract: ContractRef,
        operation: String,
        payload: Data = Data("null".utf8),
        expectedDescriptorDigest: String? = nil,
        lifetimeSeconds: TimeInterval = 240,
        now: Date = Date()
    ) throws -> SealedRequest {
        let (outer, pending) = try seal(
            providerPublicKey: providerPublicKey, targetIdentity: targetIdentity, contract: contract,
            operation: operation, payload: payload, expectedDescriptorDigest: expectedDescriptorDigest,
            lifetime: min(max(lifetimeSeconds, 1), handoffSealedMaximumLifetime),
            answerLifetime: handoffSealedMaximumLifetime, now: now)
        let envelope = try JSONEncoder().encode(outer)
        try keep(pending, now: now)
        return SealedRequest(envelope: envelope, pending: pending)
    }

    public func receiveResponse(url: URL, now: Date = Date()) throws -> Data {
        try receive(HandoffCrypto.decodeURL(url), maximumLifetime: handoffLinkMaximumLifetime, now: now)
    }

    /// Opens a sealed answer: the `ext.io.pc/v1` response's payload, or its error thrown as a
    /// `RemoteError`. The answer must be to a request this client (or another with the same
    /// pending file) made, sealed by the provider it was sent to, and not seen before.
    public func receiveSealedResponse(_ envelope: Data, now: Date = Date()) throws -> Data {
        let outer: HandoffOuterEnvelope
        do {
            outer = try JSONDecoder().decode(HandoffOuterEnvelope.self, from: envelope)
        } catch {
            throw MobilePeerError.invalid
        }
        return try receive(outer, maximumLifetime: handoffSealedMaximumLifetime, now: now)
    }

    /// The requests still waiting for an answer, for a caller started again to know what to collect.
    public func pending(now: Date = Date()) throws -> [Pending] {
        if let file {
            return try file.update { object in
                Self.prune(&object, now: now)
                return object.values.compactMap { Self.pending(from: $0) }.sorted { $0.expiresAt < $1.expiresAt }
            }
        }
        return lock.withLock {
            pendingByID = pendingByID.filter { $0.value.answerBy > now }
            return pendingByID.values.sorted { $0.expiresAt < $1.expiresAt }
        }
    }

    private func seal(
        providerPublicKey: String, targetIdentity: Identity, contract: ContractRef, operation: String,
        payload: Data, expectedDescriptorDigest: String?, lifetime: TimeInterval, answerLifetime: TimeInterval,
        now: Date
    ) throws -> (HandoffOuterEnvelope, Pending) {
        let id = UUID().uuidString.lowercased()
        let nonce = MobilePeerEncoding.base64URLEncode(MobilePeerEncoding.randomBytes(18))
        // Whole seconds, as the envelope carries them.
        let expiryDate = Date(timeIntervalSince1970: (now.timeIntervalSince1970 + lifetime).rounded(.down))
        let expiresAt = MobilePeerEncoding.rfc3339(expiryDate)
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
            "deadline": expiresAt,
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
        _ = try MobilePeerServices.validateHandoffRequest(innerJSON, policy: handoffPolicy(now: now, maximumLifetime: lifetime))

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
        let pending = Pending(
            id: id,
            nonce: nonce,
            providerPublicKey: providerPublicKey,
            expectedDescriptorDigest: expectedDescriptorDigest,
            expiresAt: expiryDate,
            answerBy: expiryDate.addingTimeInterval(answerLifetime)
        )
        return (outer, pending)
    }

    private func keep(_ pending: Pending, now: Date) throws {
        if let file {
            try file.update { object in
                Self.prune(&object, now: now)
                object[pending.id] = Self.json(pending)
            }
            return
        }
        lock.withLock { pendingByID[pending.id] = pending }
    }

    /// The request an answer is for; `remove` takes it, so that it is answered once.
    private func find(_ id: String, remove: Bool, now: Date) throws -> Pending? {
        if let file {
            return try file.update { object in
                Self.prune(&object, now: now)
                return (remove ? object.removeValue(forKey: id) : object[id]).flatMap(Self.pending(from:))
            }
        }
        return lock.withLock { remove ? pendingByID.removeValue(forKey: id) : pendingByID[id] }
    }

    private func receive(_ outer: HandoffOuterEnvelope, maximumLifetime: TimeInterval, now: Date) throws -> Data {
        guard outer.kind == "response" else { throw MobilePeerError.invalid }
        // The request is taken only once its answer has opened, so an envelope that merely names it
        // (from whoever carries the answers) leaves it waiting for the real one.
        guard let pending = try find(outer.id, remove: false, now: now) else {
            throw MobilePeerError.notFound
        }
        let policy = try handoffPolicy(now: now, maximumLifetime: maximumLifetime)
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
        guard try find(outer.id, remove: true, now: now) != nil else { throw MobilePeerError.notFound }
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

    private static func prune(_ object: inout [String: Any], now: Date) {
        object = object.filter { pending(from: $0.value).map { $0.answerBy > now } ?? false }
    }

    private static func json(_ pending: Pending) -> [String: Any] {
        var object: [String: Any] = [
            "id": pending.id,
            "nonce": pending.nonce,
            "providerPublicKey": pending.providerPublicKey,
            "expiresAt": pending.expiresAt.timeIntervalSince1970,
            "answerBy": pending.answerBy.timeIntervalSince1970,
        ]
        if let digest = pending.expectedDescriptorDigest { object["expectedDescriptorDigest"] = digest }
        return object
    }

    private static func pending(from value: Any) -> Pending? {
        guard let object = value as? [String: Any], let id = object["id"] as? String,
              let nonce = object["nonce"] as? String, let key = object["providerPublicKey"] as? String,
              let expiresAt = object["expiresAt"] as? Double, let answerBy = object["answerBy"] as? Double else {
            return nil
        }
        return Pending(id: id, nonce: nonce, providerPublicKey: key,
                       expectedDescriptorDigest: object["expectedDescriptorDigest"] as? String,
                       expiresAt: Date(timeIntervalSince1970: expiresAt), answerBy: Date(timeIntervalSince1970: answerBy))
    }
}

/// Provider handler for incoming handoff RPCs: by HTTPS Universal Link or App Link
/// (`handleRequest(url:...)`), or as sealed calls that anything may carry (`handleSealedRequest`).
///
/// A provider woken to answer sealed calls is often a new process each time. Give it a replay cache
/// with a file, so a request delivered twice is answered once. A request is recorded as seen before
/// it runs: if the process ends while it runs, it is not run again.
public final class HandoffResponder: Sendable {
    public struct CallerContext: Sendable {
        public let callbackURL: String
        public let publicKeyBase64URL: String
        public let id: String
        public let nonce: String
        public let operation: String
        public let contract: ContractRef
    }

    /// A sealed answer: `envelope` is the JSON of a handoff envelope sealed to the caller's key,
    /// for whatever carries it back to `callbackURL`, the address the caller gave.
    public struct SealedResponse: Sendable {
        public let envelope: Data
        public let callbackURL: String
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
        let (outer, callback) = try await answer(
            HandoffCrypto.decodeURL(url), service: service, authorizeCaller: authorizeCaller,
            lifetime: min(max(lifetimeSeconds, 1), handoffLinkMaximumLifetime),
            maximumLifetime: handoffLinkMaximumLifetime, now: now)
        return try HandoffCrypto.encodeURL(baseURL: callback, envelope: outer)
    }

    /// Opens a sealed request, checks it against the service's descriptor, asks `authorizeCaller`
    /// whether to answer the key that signed it, runs it through `service` as a socket call would
    /// be, and seals the answer to the caller's key.
    public func handleSealedRequest(
        _ envelope: Data,
        service: PeerService,
        authorizeCaller: @Sendable (CallerContext) async throws -> Void,
        lifetimeSeconds: TimeInterval = 240,
        now: Date = Date()
    ) async throws -> SealedResponse {
        let request: HandoffOuterEnvelope
        do {
            request = try JSONDecoder().decode(HandoffOuterEnvelope.self, from: envelope)
        } catch {
            throw MobilePeerError.invalid
        }
        let (outer, callback) = try await answer(
            request, service: service, authorizeCaller: authorizeCaller,
            lifetime: min(max(lifetimeSeconds, 1), handoffSealedMaximumLifetime),
            maximumLifetime: handoffSealedMaximumLifetime, now: now)
        return SealedResponse(envelope: try JSONEncoder().encode(outer), callbackURL: callback)
    }

    private func answer(
        _ outer: HandoffOuterEnvelope,
        service: PeerService,
        authorizeCaller: @Sendable (CallerContext) async throws -> Void,
        lifetime: TimeInterval,
        maximumLifetime: TimeInterval,
        now: Date
    ) async throws -> (HandoffOuterEnvelope, String) {
        guard outer.kind == "request" else { throw MobilePeerError.invalid }
        let policy = try handoffPolicy(now: now, maximumLifetime: maximumLifetime)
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
        let expiryDate = Date(timeIntervalSince1970: (now.timeIntervalSince1970 + lifetime).rounded(.down))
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
        return (responseOuter, callerCB)
    }
}

/// The engine's handoff policy at `now`: the default lifetime bound (one minute) for a link, or a
/// longer one, up to the engine's five minutes, for a sealed call.
private func handoffPolicy(now: Date, maximumLifetime: TimeInterval) throws -> Data {
    var policy: [String: Any] = ["now": MobilePeerEncoding.rfc3339(now)]
    if maximumLifetime > handoffLinkMaximumLifetime {
        policy["maxLifetimeMilliseconds"] = 300_000
    }
    return try JSONSerialization.data(withJSONObject: policy, options: [])
}
