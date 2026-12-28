import CryptoKit
import ExtGuest
import ExtPeer
import Foundation
import Network

/// Active-only paired loopback session server (`127.0.0.1:0`) authenticated by
/// a C-validated `Endpoint` token plus mutual P-256 ECDH/ECDSA handshake and
/// monotonic-nonce AES-256-GCM length-prefixed framing.
/// Wire-compatible with `io.ext.peer.PairedSessionPeer` on Android/JVM.
public final class PairedSessionServer: @unchecked Sendable {
    public let identityKey: MobilePeerIdentityKey
    public let token: String
    public let expiresAt: Date
    public private(set) var endpointJSON: Data = Data()
    public private(set) var port: UInt16 = 0

    private let service: PeerService
    private let expectedClientPublicKey: String?
    private let listener: NWListener
    private let queue = DispatchQueue(label: "io.ext.peer.paired.server")

    public init(
        identityKey: MobilePeerIdentityKey,
        service: PeerService,
        expectedClientPublicKey: String? = nil,
        lifetimeSeconds: TimeInterval = 300
    ) throws {
        self.identityKey = identityKey
        self.service = service
        self.expectedClientPublicKey = expectedClientPublicKey
        self.token = MobilePeerEncoding.base64URLEncode(MobilePeerEncoding.randomBytes(24))
        self.expiresAt = Date().addingTimeInterval(min(max(lifetimeSeconds, 5), 3600))
        let params = NWParameters.tcp
        params.requiredLocalEndpoint = NWEndpoint.hostPort(host: "127.0.0.1", port: .any)
        self.listener = try NWListener(using: params)
    }

    deinit {
        stop()
    }

    public func start() async throws -> Data {
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<Data, Error>) in
            let once = ResumeOnce()
            listener.stateUpdateHandler = { [weak self] state in
                guard let self else { return }
                switch state {
                case .ready:
                    guard once.claim() else { return }
                    guard let port = self.listener.port else {
                        cont.resume(throwing: MobilePeerError.io)
                        return
                    }
                    self.port = port.rawValue
                    do {
                        let ep = try JSONSerialization.data(withJSONObject: [
                            "scheme": "tcp",
                            "address": "127.0.0.1:\(port.rawValue)",
                            "token": self.token,
                            "expiresAt": MobilePeerEncoding.rfc3339(self.expiresAt),
                        ])
                        let policy = try JSONSerialization.data(withJSONObject: [
                            "schemes": ["tcp"],
                            "maxLifetimeMilliseconds": 3_600_000,
                        ])
                        try Endpoint.validate(ep, policy: policy)
                        self.endpointJSON = ep
                        cont.resume(returning: ep)
                    } catch {
                        cont.resume(throwing: error)
                    }
                case .failed:
                    guard once.claim() else { return }
                    cont.resume(throwing: MobilePeerError.io)
                case .cancelled:
                    guard once.claim() else { return }
                    cont.resume(throwing: MobilePeerError.closed)
                default:
                    break
                }
            }
            listener.newConnectionHandler = { [weak self] conn in
                guard let self else {
                    conn.cancel()
                    return
                }
                self.handle(conn)
            }
            listener.start(queue: queue)
        }
    }

    public func stop() {
        listener.cancel()
    }

    private func handle(_ conn: NWConnection) {
        conn.start(queue: queue)
        Task {
            defer { conn.cancel() }
            do {
                guard Date() < expiresAt else { throw MobilePeerError.expired }
                let msg1Data = try await NWFrameIO.readFrame(conn)
                guard let msg1 = try JSONSerialization.jsonObject(with: msg1Data) as? [String: Any],
                      (msg1["v"] as? Int) == 1,
                      let clientToken = msg1["token"] as? String,
                      let clientPub = msg1["clientPub"] as? String,
                      let clientEpk = msg1["clientEpk"] as? String,
                      let clientNonce = msg1["clientNonce"] as? String,
                      let clientSigB64 = msg1["sig"] as? String else {
                    throw MobilePeerError.invalid
                }
                guard PairedSessionCrypto.constantTimeEquals(clientToken, token) else {
                    throw MobilePeerError.denied
                }
                if let expected = expectedClientPublicKey, expected != clientPub {
                    throw MobilePeerError.denied
                }
                let c2sSignInput = Data("ext.session.c2s/v1|\(clientToken)|\(clientPub)|\(clientEpk)|\(clientNonce)|\(identityKey.publicKeyBase64URL)".utf8)
                guard PairedSessionCrypto.verify(publicKeyB64: clientPub, signatureB64: clientSigB64, message: c2sSignInput) else {
                    throw MobilePeerError.denied
                }
                let serverEphemeral = P256.KeyAgreement.PrivateKey()
                let serverEpk = MobilePeerEncoding.base64URLEncode(serverEphemeral.publicKey.x963Representation)
                let serverNonce = MobilePeerEncoding.base64URLEncode(MobilePeerEncoding.randomBytes(18))
                let s2cSignInput = Data("ext.session.s2c/v1|\(clientToken)|\(clientPub)|\(clientEpk)|\(clientNonce)|\(identityKey.publicKeyBase64URL)|\(serverEpk)|\(serverNonce)".utf8)
                let serverSig = try identityKey.signingKey.signature(for: s2cSignInput).derRepresentation
                let msg2Data = try JSONSerialization.data(withJSONObject: [
                    "v": 1,
                    "serverPub": identityKey.publicKeyBase64URL,
                    "serverEpk": serverEpk,
                    "serverNonce": serverNonce,
                    "sig": MobilePeerEncoding.base64URLEncode(serverSig),
                ])
                try await NWFrameIO.writeFrame(conn, data: msg2Data)

                let (c2sKey, s2cKey) = try PairedSessionCrypto.deriveSessionKeys(
                    privateKey: serverEphemeral,
                    peerEphemeralB64: clientEpk,
                    token: clientToken,
                    clientNonce: clientNonce,
                    serverNonce: serverNonce
                )
                let cipher = SessionCipher(sendKey: s2cKey, recvKey: c2sKey)
                while true {
                    let encrypted = try await NWFrameIO.readFrame(conn)
                    let plaintext = try cipher.open(encrypted)
                    guard let obj = try JSONSerialization.jsonObject(with: plaintext) as? [String: Any],
                          let op = obj["op"] as? String else {
                        break
                    }
                    let reply: Data
                    if op == "descriptor" {
                        reply = try service.descriptorJSON()
                    } else if op == "call", let reqObj = obj["request"] {
                        let reqData = try JSONSerialization.data(withJSONObject: reqObj, options: [])
                        reply = try await service.invoke(reqData)
                    } else {
                        break
                    }
                    try await NWFrameIO.writeFrame(conn, data: cipher.seal(reply))
                }
            } catch {
                return
            }
        }
    }
}

/// Client for `PairedSessionServer` and `io.ext.peer.PairedSessionPeer`.
public final class PairedSessionClient: @unchecked Sendable {
    public let identityKey: MobilePeerIdentityKey
    public let expectedServerPublicKey: String
    private let token: String
    private let conn: NWConnection
    private let cipher: SessionCipher
    private let queue = DispatchQueue(label: "io.ext.peer.paired.client")

    private init(
        identityKey: MobilePeerIdentityKey,
        expectedServerPublicKey: String,
        token: String,
        conn: NWConnection,
        cipher: SessionCipher
    ) {
        self.identityKey = identityKey
        self.expectedServerPublicKey = expectedServerPublicKey
        self.token = token
        self.conn = conn
        self.cipher = cipher
    }

    public static func connect(
        endpointJSON: Data,
        expectedServerPublicKey: String,
        clientIdentityKey: MobilePeerIdentityKey,
        now: Date = Date()
    ) async throws -> PairedSessionClient {
        let policy = try JSONSerialization.data(withJSONObject: [
            "schemes": ["tcp"],
            "maxLifetimeMilliseconds": 3_600_000,
            "now": MobilePeerEncoding.rfc3339(now),
        ])
        do {
            try Endpoint.validate(endpointJSON, policy: policy)
        } catch EndpointError.expired {
            throw MobilePeerError.expired
        } catch EndpointError.denied {
            throw MobilePeerError.denied
        } catch {
            throw MobilePeerError.invalid
        }
        guard let ep = try JSONSerialization.jsonObject(with: endpointJSON) as? [String: Any],
              let address = ep["address"] as? String,
              let token = ep["token"] as? String, !token.isEmpty,
              let (host, port) = PairedSessionCrypto.splitHostPort(address) else {
            throw MobilePeerError.invalid
        }
        let conn = NWConnection(host: NWEndpoint.Host(host), port: NWEndpoint.Port(rawValue: port)!, using: .tcp)
        let queue = DispatchQueue(label: "io.ext.peer.paired.connect")
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<Void, Error>) in
            let once = ResumeOnce()
            conn.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    guard once.claim() else { return }
                    cont.resume()
                case .failed:
                    guard once.claim() else { return }
                    cont.resume(throwing: MobilePeerError.io)
                case .cancelled:
                    guard once.claim() else { return }
                    cont.resume(throwing: MobilePeerError.closed)
                default:
                    break
                }
            }
            conn.start(queue: queue)
        }
        do {
            let clientEphemeral = P256.KeyAgreement.PrivateKey()
            let clientEpk = MobilePeerEncoding.base64URLEncode(clientEphemeral.publicKey.x963Representation)
            let clientNonce = MobilePeerEncoding.base64URLEncode(MobilePeerEncoding.randomBytes(18))
            let c2sSignInput = Data("ext.session.c2s/v1|\(token)|\(clientIdentityKey.publicKeyBase64URL)|\(clientEpk)|\(clientNonce)|\(expectedServerPublicKey)".utf8)
            let clientSig = try clientIdentityKey.signingKey.signature(for: c2sSignInput).derRepresentation
            let msg1 = try JSONSerialization.data(withJSONObject: [
                "v": 1,
                "token": token,
                "clientPub": clientIdentityKey.publicKeyBase64URL,
                "clientEpk": clientEpk,
                "clientNonce": clientNonce,
                "sig": MobilePeerEncoding.base64URLEncode(clientSig),
            ])
            try await NWFrameIO.writeFrame(conn, data: msg1)
            let msg2Data = try await NWFrameIO.readFrame(conn)
            guard let msg2 = try JSONSerialization.jsonObject(with: msg2Data) as? [String: Any],
                  (msg2["v"] as? Int) == 1,
                  let serverPub = msg2["serverPub"] as? String,
                  let serverEpk = msg2["serverEpk"] as? String,
                  let serverNonce = msg2["serverNonce"] as? String,
                  let serverSigB64 = msg2["sig"] as? String else {
                throw MobilePeerError.invalid
            }
            guard serverPub == expectedServerPublicKey else {
                throw MobilePeerError.mismatch
            }
            let s2cSignInput = Data("ext.session.s2c/v1|\(token)|\(clientIdentityKey.publicKeyBase64URL)|\(clientEpk)|\(clientNonce)|\(serverPub)|\(serverEpk)|\(serverNonce)".utf8)
            guard PairedSessionCrypto.verify(publicKeyB64: serverPub, signatureB64: serverSigB64, message: s2cSignInput) else {
                throw MobilePeerError.denied
            }
            let (c2sKey, s2cKey) = try PairedSessionCrypto.deriveSessionKeys(
                privateKey: clientEphemeral,
                peerEphemeralB64: serverEpk,
                token: token,
                clientNonce: clientNonce,
                serverNonce: serverNonce
            )
            let cipher = SessionCipher(sendKey: c2sKey, recvKey: s2cKey)
            return PairedSessionClient(
                identityKey: clientIdentityKey,
                expectedServerPublicKey: expectedServerPublicKey,
                token: token,
                conn: conn,
                cipher: cipher
            )
        } catch {
            conn.cancel()
            throw error
        }
    }

    public func descriptor() async throws -> Data {
        let req = try JSONSerialization.data(withJSONObject: ["op": "descriptor"], options: [])
        try await NWFrameIO.writeFrame(conn, data: cipher.seal(req))
        let encrypted = try await NWFrameIO.readFrame(conn)
        return try cipher.open(encrypted)
    }

    public func call(request: Data) async throws -> Data {
        let reqObj = try JSONSerialization.jsonObject(with: request)
        let envelope = try JSONSerialization.data(withJSONObject: ["op": "call", "request": reqObj], options: [])
        try await NWFrameIO.writeFrame(conn, data: cipher.seal(envelope))
        let encrypted = try await NWFrameIO.readFrame(conn)
        return try cipher.open(encrypted)
    }

    public func close() {
        conn.cancel()
    }
}

private final class SessionCipher: @unchecked Sendable {
    private let lock = NSLock()
    private let sendKey: SymmetricKey
    private let recvKey: SymmetricKey
    private var sendSeq: UInt64 = 0
    private var recvSeq: UInt64 = 0

    init(sendKey: SymmetricKey, recvKey: SymmetricKey) {
        self.sendKey = sendKey
        self.recvKey = recvKey
    }

    func seal(_ plaintext: Data) throws -> Data {
        let seq = lock.withLock {
            sendSeq += 1
            return sendSeq
        }
        var nonceBytes = Data(count: 4)
        let aad = MobilePeerEncoding.uint64BE(seq)
        nonceBytes.append(aad)
        let nonce = try AES.GCM.Nonce(data: nonceBytes)
        let box = try AES.GCM.seal(plaintext, using: sendKey, nonce: nonce, authenticating: aad)
        var out = Data(box.ciphertext)
        out.append(box.tag)
        return out
    }

    func open(_ combined: Data) throws -> Data {
        guard combined.count > 16 else { throw MobilePeerError.invalid }
        let seq = lock.withLock {
            recvSeq += 1
            return recvSeq
        }
        var nonceBytes = Data(count: 4)
        let aad = MobilePeerEncoding.uint64BE(seq)
        nonceBytes.append(aad)
        let nonce = try AES.GCM.Nonce(data: nonceBytes)
        let ct = combined.prefix(combined.count - 16)
        let tag = combined.suffix(16)
        let box = try AES.GCM.SealedBox(nonce: nonce, ciphertext: ct, tag: tag)
        do {
            return try AES.GCM.open(box, using: recvKey, authenticating: aad)
        } catch {
            throw MobilePeerError.crypto
        }
    }
}

enum PairedSessionCrypto {
    static func deriveSessionKeys(
        privateKey: P256.KeyAgreement.PrivateKey,
        peerEphemeralB64: String,
        token: String,
        clientNonce: String,
        serverNonce: String
    ) throws -> (SymmetricKey, SymmetricKey) {
        guard let peerData = MobilePeerEncoding.base64URLDecode(peerEphemeralB64),
              peerData.count == 65 else {
            throw MobilePeerError.invalid
        }
        let peerPub: P256.KeyAgreement.PublicKey
        let shared: SharedSecret
        do {
            peerPub = try P256.KeyAgreement.PublicKey(x963Representation: peerData)
            shared = try privateKey.sharedSecretFromKeyAgreement(with: peerPub)
        } catch {
            throw MobilePeerError.crypto
        }
        let salt = Data(SHA256.hash(data: Data("\(token)|\(clientNonce)|\(serverNonce)".utf8)))
        let c2s = shared.hkdfDerivedSymmetricKey(
            using: SHA256.self,
            salt: salt,
            sharedInfo: Data("ext.session/v1|c2s".utf8),
            outputByteCount: 32
        )
        let s2c = shared.hkdfDerivedSymmetricKey(
            using: SHA256.self,
            salt: salt,
            sharedInfo: Data("ext.session/v1|s2c".utf8),
            outputByteCount: 32
        )
        return (c2s, s2c)
    }

    static func verify(publicKeyB64: String, signatureB64: String, message: Data) -> Bool {
        guard let pubData = MobilePeerEncoding.base64URLDecode(publicKeyB64),
              let sigData = MobilePeerEncoding.base64URLDecode(signatureB64),
              let pub = try? P256.Signing.PublicKey(x963Representation: pubData),
              let sig = try? P256.Signing.ECDSASignature(derRepresentation: sigData) else {
            return false
        }
        return pub.isValidSignature(sig, for: message)
    }

    static func constantTimeEquals(_ a: String, _ b: String) -> Bool {
        let ab = Array(a.utf8)
        let bb = Array(b.utf8)
        guard ab.count == bb.count else { return false }
        var diff: UInt8 = 0
        for i in 0..<ab.count {
            diff |= ab[i] ^ bb[i]
        }
        return diff == 0
    }

    static func splitHostPort(_ address: String) -> (String, UInt16)? {
        if address.hasPrefix("[") {
            guard let close = address.firstIndex(of: "]") else { return nil }
            let host = String(address[address.index(after: address.startIndex)..<close])
            let after = address.index(after: close)
            guard after < address.endIndex, address[after] == ":",
                  let port = UInt16(address[address.index(after: after)...]), port > 0 else {
                return nil
            }
            return (host, port)
        }
        guard let colon = address.lastIndex(of: ":") else { return nil }
        let host = String(address[..<colon])
        guard let port = UInt16(address[address.index(after: colon)...]), port > 0 else { return nil }
        return (host, port)
    }
}

private final class ResumeOnce: @unchecked Sendable {
    private let lock = NSLock()
    private var done = false

    func claim() -> Bool {
        lock.withLock {
            if done { return false }
            done = true
            return true
        }
    }
}

private enum NWFrameIO {
    static let maxFrame = 24 * 1024 * 1024

    static func readExact(_ conn: NWConnection, count: Int) async throws -> Data {
        var acc = Data()
        while acc.count < count {
            let chunk: Data = try await withCheckedThrowingContinuation { cont in
                conn.receive(minimumIncompleteLength: 1, maximumLength: count - acc.count) { data, _, isComplete, error in
                    if let error {
                        cont.resume(throwing: error)
                    } else if let data, !data.isEmpty {
                        cont.resume(returning: data)
                    } else if isComplete {
                        cont.resume(throwing: MobilePeerError.closed)
                    } else {
                        cont.resume(throwing: MobilePeerError.io)
                    }
                }
            }
            acc.append(chunk)
        }
        return acc
    }

    static func readFrame(_ conn: NWConnection) async throws -> Data {
        let header = try await readExact(conn, count: 4)
        let len = Int(MobilePeerEncoding.readUInt32BE(header))
        guard len > 0, len <= maxFrame else { throw MobilePeerError.invalid }
        return try await readExact(conn, count: len)
    }

    static func writeFrame(_ conn: NWConnection, data: Data) async throws {
        guard data.count <= maxFrame else { throw MobilePeerError.invalid }
        var frame = MobilePeerEncoding.uint32BE(UInt32(data.count))
        frame.append(data)
        try await withCheckedThrowingContinuation { (cont: CheckedContinuation<Void, Error>) in
            conn.send(content: frame, completion: .contentProcessed { error in
                if let error {
                    cont.resume(throwing: error)
                } else {
                    cont.resume()
                }
            })
        }
    }
}
