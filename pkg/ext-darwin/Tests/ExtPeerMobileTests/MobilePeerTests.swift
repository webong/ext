import ExtPeerMobile
import ExtGuest
import ExtPeer
import Foundation
import XCTest

final class MobilePeerTests: XCTestCase {
    private let identity = Identity(id: "example.echo/svc", revision: "1")
    private let contractRef = ContractRef(name: "example.echo", version: "v1")
    private lazy var descriptor = Descriptor(
        identity: identity,
        contracts: [Contract(name: "example.echo", version: "v1", operations: [Operation(name: "echo")])]
    )

    private func makeEchoService(allowedOp: String = "echo") throws -> PeerService {
        try PeerService(
            descriptor: descriptor,
            authorize: { call in
                guard call.operation == allowedOp else { throw PeerError.denied }
            },
            handler: { call in call.payload }
        )
    }

    func testSharedFixtureCases() throws {
        let fixture = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent().deletingLastPathComponent()
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            .appendingPathComponent("lib/pledge/testdata/v1/mobile-peer-cases.json")
        let data = try Data(contentsOf: fixture)
        let doc = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        let cases = doc["cases"] as! [[String: Any]]
        XCTAssertGreaterThanOrEqual(cases.count, 50)
        for c in cases {
            let name = c["name"] as! String
            let op = c["operation"] as! String
            let want = c["status"] as! String
            let inputData = try JSONSerialization.data(withJSONObject: c["input"]!, options: [])
            do {
                let gotData = try MobilePeerServices.call(op, input: inputData)
                XCTAssertEqual(want, "ok", "case \(name)")
                if let wantResult = c["result"] {
                    let gotObj = try JSONSerialization.jsonObject(with: gotData) as! NSDictionary
                    let wantObj = wantResult as! NSDictionary
                    XCTAssertEqual(gotObj, wantObj, "case \(name) result")
                }
            } catch let err as MobilePeerError {
                let got: String
                switch err {
                case .invalid: got = "invalid"
                case .denied: got = "denied"
                case .expired: got = "expired"
                case .mismatch: got = "mismatch"
                case .notFound: got = "not_found"
                case .ambiguous: got = "ambiguous"
                case .engine(4): got = "unsupported"
                default: got = "\(err)"
                }
                XCTAssertEqual(got, want, "case \(name)")
            }
        }
    }

    private func repoFile(_ path: String) -> URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent().deletingLastPathComponent()
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            .appendingPathComponent(path)
    }

    private func code(_ error: Error) -> String {
        switch error as? MobilePeerError {
        case .invalid?: return "invalid"
        case .mismatch?: return "mismatch"
        case .denied?: return "denied"
        default: return "\(error)"
        }
    }

    func testPeerDirectoryContractFixtures() throws {
        let data = try Data(contentsOf: repoFile("tests/fixtures/peer/directory/v1/cases.json"))
        let doc = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        let directory = try JSONSerialization.data(withJSONObject: doc["directory"]!)
        let requests = doc["request"] as! [[String: Any]], results = doc["result"] as! [[String: Any]]
        XCTAssertGreaterThanOrEqual(requests.count + results.count, 20)
        func check(_ c: [String: Any], _ body: () throws -> Void) {
            let want = (c["code"] as? String) ?? "ok"
            var got = "ok"
            do { try body() } catch { got = code(error) }
            XCTAssertEqual(got, want, "case \(c["name"]!)")
        }
        for c in requests {
            check(c) {
                _ = try MobilePeerServices.validateDirectoryRequest(
                    JSONSerialization.data(withJSONObject: c["request"]!, options: [.fragmentsAllowed]))
            }
        }
        for c in results {
            check(c) {
                _ = try PeerDirectory.introductions(
                    from: JSONSerialization.data(withJSONObject: c["result"]!),
                    directory: directory,
                    request: JSONSerialization.data(withJSONObject: c["request"]!))
            }
        }
    }

    private func binderBinding(_ id: String, cert: String, introducedBy: String? = nil) -> Data {
        var s = #"{"version":1,"identity":{"id":"\#(id)","revision":"1"},"descriptorDigest":"\#(String(repeating: "a", count: 64))","#
        s += #""contracts":[{"name":"example.echo","version":"v1","operations":[{"name":"echo"}]}],"#
        s += #""transport":{"kind":"android_binder","packageName":"org.example.peer","serviceClass":"org.example.peer.ExtService","signingCertSha256":["\#(cert)"]}"#
        if let introducedBy { s += #","introducedBy":\#(introducedBy)"# }
        return Data((s + "}").utf8)
    }

    private func list(_ guest: Guest, payload: String) throws -> [String: Any] {
        let deadline = ISO8601DateFormatter().string(from: Date().addingTimeInterval(30))
        let request = #"{"apiVersion":"ext.io.pc/v1","id":"dir-1","plugin":{"id":"example.dir/host","revision":"2"},"contract":{"name":"ext.peer.directory","version":"v1"},"operation":"list","deadline":"\#(deadline)","payload":\#(payload)}"#
        return try JSONSerialization.jsonObject(with: guest.invoke(Data(request.utf8))) as! [String: Any]
    }

    func testPeerDirectoryIntroducesAndSelectKeepsFirstHand() throws {
        let me = #"{"id":"example.dir/host","revision":"2"}"#
        // The directory knows one peer, recorded by someone else: it introduces it in its own name.
        let known = [binderBinding("example.alpha/svc", cert: String(repeating: "d", count: 64),
                                   introducedBy: #"{"id":"example.other/dir","revision":"1"}"#)]
        let guest = try Guest(
            descriptor: Descriptor(identity: Identity(id: "example.dir/host", revision: "2"),
                                   contracts: [PeerDirectory.contractDeclaration]),
            handler: PeerDirectory.handler(directory: Data(me.utf8), records: { known }))
        let request = #"{"contract":{"name":"example.echo","version":"v1"},"operation":"echo"}"#
        let response = try list(guest, payload: request)
        XCTAssertNil(response["error"])
        let result = try JSONSerialization.data(withJSONObject: response["payload"]!)
        // The consumer's own binding to the directory names it; that identity is what it checks.
        let got = try PeerDirectory.introductions(from: result, directory: Data(me.utf8), request: Data(request.utf8))
        XCTAssertEqual(got.records.count, 1)
        XCTAssertFalse(got.truncated)
        let introduced = try JSONSerialization.jsonObject(with: got.records[0]) as! [String: Any]
        XCTAssertEqual(introduced["introducedBy"] as? NSDictionary, ["id": "example.dir/host", "revision": "2"])
        XCTAssertThrowsError(try PeerDirectory.introductions(
            from: result, directory: Data(#"{"id":"example.dir/other","revision":"1"}"#.utf8), request: Data(request.utf8))) {
            XCTAssertEqual(self.code($0), "mismatch")
        }
        // Beside a first-hand binding of the same peer with other pins, select refuses to choose.
        let requirement = Data(#"{"contract":{"name":"example.echo","version":"v1"},"operation":"echo"}"#.utf8)
        let firstHand = binderBinding("example.alpha/svc", cert: String(repeating: "c", count: 64))
        XCTAssertThrowsError(try MobilePeerServices.selectPeer(candidates: [firstHand, got.records[0]], requirement: requirement)) {
            XCTAssertEqual(self.code($0), "mismatch")
        }
        XCTAssertNoThrow(try MobilePeerServices.selectPeer(candidates: [got.records[0]], requirement: requirement))
        // The directory refuses a request too large or malformed, and the consumer sees why.
        let big = #"{"identity":{"id":"\#(String(repeating: "x", count: 5000))","revision":"1"}}"#
        for (payload, want) in [(big, "too_large"), (#"{"limit":0}"#, "invalid")] {
            let error = try list(guest, payload: payload)["error"] as? [String: Any]
            XCTAssertEqual(error?["code"] as? String, want)
        }
    }

    func testHandoffRoundtripReplayExpiryAndTamper() async throws {
        let callerKey = MobilePeerIdentityKey()
        let providerKey = MobilePeerIdentityKey()
        let client = HandoffClient(identityKey: callerKey, callbackURL: "https://caller.example/cb")
        let responder = HandoffResponder(identityKey: providerKey)
        let service = try makeEchoService()
        let descDigest = Data(try service.descriptorJSON())
        let now = Date(timeIntervalSince1970: 1_900_000_000)

        let req = try client.makeRequestURL(
            providerURL: "https://provider.example/ext",
            providerPublicKey: providerKey.publicKeyBase64URL,
            targetIdentity: identity,
            contract: contractRef,
            operation: "echo",
            payload: Data(#"{"hello":"mobile"}"#.utf8),
            lifetimeSeconds: 30,
            now: now
        )
        XCTAssertTrue(req.url.absoluteString.hasPrefix("https://provider.example/ext#ext="))
        XCTAssertNil(req.url.query)

        let cbURL = try await responder.handleRequest(
            url: req.url,
            service: service,
            authorizeCaller: { ctx in
                XCTAssertEqual(ctx.callbackURL, "https://caller.example/cb")
                XCTAssertEqual(ctx.publicKeyBase64URL, callerKey.publicKeyBase64URL)
            },
            now: now
        )
        let reply = try client.receiveResponse(url: cbURL, now: now)
        let replyObj = try JSONSerialization.jsonObject(with: reply) as! [String: String]
        XCTAssertEqual(replyObj["hello"], "mobile")
        XCTAssertFalse(descDigest.isEmpty)

        // Replay must be rejected.
        do {
            _ = try await responder.handleRequest(url: req.url, service: service, authorizeCaller: { _ in }, now: now)
            XCTFail("expected replay denial")
        } catch MobilePeerError.denied {}

        // Expired request must be rejected.
        let freshResponder = HandoffResponder(identityKey: providerKey)
        do {
            _ = try await freshResponder.handleRequest(
                url: req.url,
                service: service,
                authorizeCaller: { _ in },
                now: now.addingTimeInterval(60)
            )
            XCTFail("expected expiry")
        } catch MobilePeerError.expired {}

        // Tampered ciphertext must be rejected.
        var tampered = try HandoffCrypto.decodeURL(req.url)
        tampered = HandoffOuterEnvelope(
            v: tampered.v, kind: tampered.kind, id: tampered.id, nonce: tampered.nonce,
            expiresAt: tampered.expiresAt, callback: tampered.callback, senderPub: tampered.senderPub,
            epk: tampered.epk, ciphertext: String(tampered.ciphertext.reversed()), sig: tampered.sig
        )
        let tamperedURL = try HandoffCrypto.encodeURL(baseURL: "https://provider.example/ext", envelope: tampered)
        do {
            _ = try await HandoffResponder(identityKey: providerKey)
                .handleRequest(url: tamperedURL, service: service, authorizeCaller: { _ in }, now: now)
            XCTFail("expected tamper denial")
        } catch MobilePeerError.denied {}

        // Non-HTTPS URL must be denied.
        XCTAssertThrowsError(try HandoffCrypto.encodeURL(baseURL: "http://provider.example/ext", envelope: tampered)) { err in
            XCTAssertEqual(err as? MobilePeerError, .denied)
        }
    }

    func testSealedCallOutlivesTheProcessesOnEachSide() async throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("ext-sealed-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: dir) }
        let callerKey = MobilePeerIdentityKey()
        let providerKey = MobilePeerIdentityKey()
        let service = try makeEchoService()
        let now = Date(timeIntervalSince1970: 1_900_000_000)
        // Each process of an app makes its client or responder again, over the same files.
        func client() -> HandoffClient {
            HandoffClient(identityKey: callerKey, callbackURL: "https://caller.example/inbox",
                          replayCache: NonceReplayCache(fileURL: dir.appendingPathComponent("caller.seen.json")),
                          pendingFileURL: dir.appendingPathComponent("caller.pending.json"))
        }
        func responder() -> HandoffResponder {
            HandoffResponder(identityKey: providerKey,
                             replayCache: NonceReplayCache(fileURL: dir.appendingPathComponent("provider.seen.json")))
        }

        // A sealed request lives up to 290 seconds; a link stays at one minute.
        let sealed = try client().makeSealedRequest(
            providerPublicKey: providerKey.publicKeyBase64URL, targetIdentity: identity, contract: contractRef,
            operation: "echo", payload: Data(#"{"hello":"later"}"#.utf8), lifetimeSeconds: 600, now: now)
        XCTAssertEqual(sealed.pending.expiresAt, now.addingTimeInterval(290))
        let link = try HandoffClient(identityKey: callerKey, callbackURL: "https://caller.example/cb").makeRequestURL(
            providerURL: "https://provider.example/ext", providerPublicKey: providerKey.publicKeyBase64URL,
            targetIdentity: identity, contract: contractRef, operation: "echo", lifetimeSeconds: 600, now: now)
        XCTAssertEqual(link.pending.expiresAt, now.addingTimeInterval(60))
        XCTAssertNil(String(data: sealed.envelope, encoding: .utf8)?.range(of: "later"), "the carrier sees only ciphertext")

        // The provider answers it more than a minute later, in a process of its own.
        let answer = try await responder().handleSealedRequest(
            sealed.envelope, service: service,
            authorizeCaller: { ctx in XCTAssertEqual(ctx.publicKeyBase64URL, callerKey.publicKeyBase64URL) },
            now: now.addingTimeInterval(200))
        XCTAssertEqual(answer.callbackURL, "https://caller.example/inbox")
        // Delivered again, to the next process, it is refused.
        do {
            _ = try await responder().handleSealedRequest(sealed.envelope, service: service, authorizeCaller: { _ in },
                                                          now: now.addingTimeInterval(210))
            XCTFail("expected replay denial")
        } catch MobilePeerError.denied {}

        // A caller started again knows what it waits for. An answer it cannot open, here sealed by
        // another key under the same id, leaves the request waiting for the real one.
        XCTAssertEqual(try client().pending(now: now.addingTimeInterval(300)).map(\.id), [sealed.pending.id])
        let outer = try JSONDecoder().decode(HandoffOuterEnvelope.self, from: answer.envelope)
        let forged = try HandoffCrypto.seal(
            kind: "response", id: outer.id, nonce: outer.nonce, expiresAt: outer.expiresAt, callback: nil,
            plaintext: Data("{}".utf8), sender: MobilePeerIdentityKey(), recipientPublicKeyBase64URL: callerKey.publicKeyBase64URL)
        XCTAssertThrowsError(try client().receiveSealedResponse(JSONEncoder().encode(forged), now: now.addingTimeInterval(300))) {
            XCTAssertEqual($0 as? MobilePeerError, .mismatch)
        }
        let reply = try client().receiveSealedResponse(answer.envelope, now: now.addingTimeInterval(400))
        XCTAssertEqual(try JSONSerialization.jsonObject(with: reply) as? [String: String], ["hello": "later"])
        XCTAssertEqual(try client().pending(now: now.addingTimeInterval(400)), [])
        XCTAssertThrowsError(try client().receiveSealedResponse(answer.envelope, now: now.addingTimeInterval(401))) {
            XCTAssertEqual($0 as? MobilePeerError, .notFound)
        }

        // A request nobody answered is dropped once its answer could no longer come.
        let unanswered = try client().makeSealedRequest(
            providerPublicKey: providerKey.publicKeyBase64URL, targetIdentity: identity, contract: contractRef,
            operation: "echo", now: now)
        XCTAssertEqual(try client().pending(now: now.addingTimeInterval(10)).map(\.id), [unanswered.pending.id])
        XCTAssertEqual(try client().pending(now: unanswered.pending.answerBy), [])

        // A state file that is not what the SDK wrote refuses everything rather than forget.
        let corrupt = dir.appendingPathComponent("corrupt.seen.json")
        try Data("not json".utf8).write(to: corrupt)
        XCTAssertFalse(NonceReplayCache(fileURL: corrupt).checkAndInsert(senderPub: "k", nonce: "n", expiresAt: .distantFuture))
        XCTAssertTrue(NonceReplayCache(fileURL: dir.appendingPathComponent("fresh.seen.json"))
            .checkAndInsert(senderPub: "k", nonce: "n", expiresAt: .distantFuture))
    }

    func testAppGroupLedgerAndSocketRoundtrip() throws {
        // A device's App Group container (/private/var/mobile/Containers/Shared/AppGroup/<UUID>)
        // leaves room under Darwin's sun_path limit; the Simulator's containers and temporary
        // directory sit under the host's home and do not, so the server there refuses them
        // (checked below) and this test binds under /tmp instead.
        let temporary = FileManager.default.temporaryDirectory.path
        let root = temporary.utf8.count + 32 < AppGroupSocketServer.darwinMaxSunPath ? temporary : "/tmp"
        let dir = "\(root)/ep-\(UUID().uuidString.prefix(8))"
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: dir) }

        let ledger = try AppGroupLedger(path: "\(dir)/ledger")
        defer { ledger.close() }
        let digest = String(repeating: "a", count: 64)
        let bindingObj: [String: Any] = [
            "version": 1,
            "identity": ["id": "example.echo/svc", "revision": "1"],
            "descriptorDigest": digest,
            "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
            "transport": ["kind": "ios_app_group", "groupId": "group.example.shared", "socketRelDir": "ext"],
        ]
        let bindingData = try JSONSerialization.data(withJSONObject: bindingObj)
        try ledger.save(id: "echo-1", bindingJSON: bindingData)
        XCTAssertEqual(try ledger.listBindings().count, 1)
        try ledger.remove(id: "echo-1")
        XCTAssertEqual(try ledger.listBindings().count, 0)

        let service = try makeEchoService()
        let server = try AppGroupSocketServer(baseDirectory: dir, service: service)
        server.start()
        defer { server.stop() }
        XCTAssertLessThan(server.socketPath.utf8.count, AppGroupSocketServer.darwinMaxSunPath)

        let gotDesc = try AppGroupSocketClient.descriptor(socketPath: server.socketPath)
        XCTAssertEqual(gotDesc, try service.descriptorJSON())

        let deadline = ISO8601DateFormatter().string(from: Date().addingTimeInterval(30))
        let req = try JSONSerialization.data(withJSONObject: [
            "apiVersion": ExtGuest.apiVersion,
            "id": "sock-1",
            "plugin": ["id": "example.echo/svc", "revision": "1"],
            "contract": ["name": "example.echo", "version": "v1"],
            "operation": "echo",
            "deadline": deadline,
            "payload": ["ok": true],
        ])
        let resp = try AppGroupSocketClient.call(socketPath: server.socketPath, request: req)
        let respObj = try JSONSerialization.jsonObject(with: resp) as! [String: Any]
        let payload = respObj["payload"] as! [String: Bool]
        XCTAssertEqual(payload["ok"], true)

        // A caller finds the server's socket from the binding's directory alone.
        XCTAssertEqual(AppGroupSocketClient.sockets(in: dir), [server.socketPath])

        // A server that stopped (as a provider does when iOS is about to suspend it)
        // leaves nothing to find, and its old path refuses.
        let gone = server.socketPath
        server.stop()
        XCTAssertEqual(AppGroupSocketClient.sockets(in: dir), [])
        XCTAssertThrowsError(try AppGroupSocketClient.descriptor(socketPath: gone)) { err in
            XCTAssertEqual(err as? MobilePeerError, .io)
        }

        // Overlong socket path must be rejected against Darwin sun_path limit.
        let longDir = "/" + String(repeating: "a", count: 105)
        XCTAssertThrowsError(try AppGroupSocketServer(baseDirectory: longDir, service: service)) { err in
            XCTAssertEqual(err as? MobilePeerError, .invalid)
        }
    }

    func testAppGroupClientTimesOutOnASilentListener() throws {
        // A suspended provider still listens but accepts and answers nothing.
        let temporary = FileManager.default.temporaryDirectory.path
        let root = temporary.utf8.count + 32 < AppGroupSocketServer.darwinMaxSunPath ? temporary : "/tmp"
        let dir = "\(root)/es-\(UUID().uuidString.prefix(8))"
        try FileManager.default.createDirectory(atPath: "\(dir)/0badf00d", withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let path = "\(dir)/0badf00d/s"
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        defer { Darwin.close(fd) }
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        _ = withUnsafeMutableBytes(of: &addr.sun_path) { raw in path.utf8CString.withUnsafeBytes { raw.copyMemory(from: $0) } }
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
        }
        XCTAssertEqual(bound, 0)
        XCTAssertEqual(Darwin.listen(fd, 4), 0)
        XCTAssertEqual(AppGroupSocketClient.sockets(in: dir), [path])

        let started = Date()
        XCTAssertThrowsError(try AppGroupSocketClient.descriptor(socketPath: path, timeout: 0.5)) { err in
            XCTAssertEqual(err as? MobilePeerError, .timeout)
        }
        XCTAssertLessThan(Date().timeIntervalSince(started), 5)
    }

    func testPairedSessionRoundtripAndAuthFailures() async throws {
        let serverKey = MobilePeerIdentityKey()
        let clientKey = MobilePeerIdentityKey()
        let wrongKey = MobilePeerIdentityKey()
        let service = try makeEchoService()
        let server = try PairedSessionServer(identityKey: serverKey, service: service, expectedClientPublicKey: clientKey.publicKeyBase64URL)
        let ep = try await server.start()
        defer { server.stop() }

        let client = try await PairedSessionClient.connect(
            endpointJSON: ep,
            expectedServerPublicKey: serverKey.publicKeyBase64URL,
            clientIdentityKey: clientKey
        )
        defer { client.close() }

        let gotDesc = try await client.descriptor()
        XCTAssertEqual(gotDesc, try service.descriptorJSON())

        let deadline = ISO8601DateFormatter().string(from: Date().addingTimeInterval(30))
        let req = try JSONSerialization.data(withJSONObject: [
            "apiVersion": ExtGuest.apiVersion,
            "id": "ps-1",
            "plugin": ["id": "example.echo/svc", "revision": "1"],
            "contract": ["name": "example.echo", "version": "v1"],
            "operation": "echo",
            "deadline": deadline,
            "payload": ["n": 42],
        ])
        let resp = try await client.call(request: req)
        let respObj = try JSONSerialization.jsonObject(with: resp) as! [String: Any]
        let payload = respObj["payload"] as! [String: Int]
        XCTAssertEqual(payload["n"], 42)

        // Wrong pinned server key must fail closed during mutual auth (server rejects msg1 or client detects mismatch).
        do {
            _ = try await PairedSessionClient.connect(
                endpointJSON: ep,
                expectedServerPublicKey: wrongKey.publicKeyBase64URL,
                clientIdentityKey: clientKey
            )
            XCTFail("expected mutual auth rejection")
        } catch MobilePeerError.mismatch, MobilePeerError.closed, MobilePeerError.io, MobilePeerError.denied {}

        // Expired endpoint must fail closed.
        let expiredEP = try JSONSerialization.data(withJSONObject: [
            "scheme": "tcp",
            "address": "127.0.0.1:\(server.port)",
            "token": server.token,
            "expiresAt": "2020-01-01T00:00:00Z",
        ])
        do {
            _ = try await PairedSessionClient.connect(
                endpointJSON: expiredEP,
                expectedServerPublicKey: serverKey.publicKeyBase64URL,
                clientIdentityKey: clientKey
            )
            XCTFail("expected expired")
        } catch MobilePeerError.expired {}
    }

    func testMobilePeerResolverFallbackAndAmbiguity() throws {
        let resolver = MobilePeerResolver()
        let digest = String(repeating: "a", count: 64)
        let link = try JSONSerialization.data(withJSONObject: [
            "version": 1,
            "identity": ["id": "example.link/svc", "revision": "1"],
            "descriptorDigest": digest,
            "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
            "transport": ["kind": "universal_link", "url": "https://peer.example/ext", "publicKey": MobilePeerIdentityKey().publicKeyBase64URL],
        ])
        let wasmA = try JSONSerialization.data(withJSONObject: [
            "version": 1,
            "identity": ["id": "example.a/wasm", "revision": "1"],
            "descriptorDigest": digest,
            "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
            "transport": ["kind": "wasm_local", "packageId": "example.a/wasm", "runtime": "webview"],
        ])
        let wasmB = try JSONSerialization.data(withJSONObject: [
            "version": 1,
            "identity": ["id": "example.b/wasm", "revision": "1"],
            "descriptorDigest": digest,
            "contracts": [["name": "example.echo", "version": "v1", "operations": [["name": "echo"]]]],
            "transport": ["kind": "wasm_local", "packageId": "example.b/wasm", "runtime": "wamr"],
        ])
        let req = try JSONSerialization.data(withJSONObject: [
            "contract": ["name": "example.echo", "version": "v1"],
            "operation": "echo",
        ])
        let noFG = try JSONSerialization.data(withJSONObject: ["allowForegroundSwitch": false])
        let picked = try resolver.resolve(requirement: req, runtimeCandidates: [link, wasmA], policy: noFG)
        let pickedObj = try JSONSerialization.jsonObject(with: picked) as! [String: Any]
        let pickedTransport = pickedObj["transport"] as! [String: String]
        XCTAssertEqual(pickedTransport["kind"], "wasm_local")

        XCTAssertThrowsError(try resolver.resolve(requirement: req, runtimeCandidates: [wasmA, wasmB])) { err in
            XCTAssertEqual(err as? MobilePeerError, .ambiguous)
        }
    }
}
