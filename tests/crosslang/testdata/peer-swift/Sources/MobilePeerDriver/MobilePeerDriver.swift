// JSON-line driver for the cross-language mobile peer checks (scripts/check-mobile-peer-interop.py).
// Each line is {"method":...,"input":{...}}; each answer is {"status":"ok","result":...} or
// {"status":"<code>","error":"..."}. The driver holds one identity key and serves the
// example.echo/v1 echo operation over handoff and paired sessions. The controller owns the policy.
import ExtGuest
import ExtPeer
import ExtPeerMobile
import Foundation

typealias Object = [String: Any]

let identity = Identity(id: "example.echo/svc", revision: "1")
let contract = ContractRef(name: "example.echo", version: "v1")
let callback = "https://caller.example/cb"
let provider = "https://provider.example/ext"

struct DriverError: Error { let code: String }

func code(_ error: Error) -> String {
    switch error {
    case let error as DriverError: return error.code
    case let error as MobilePeerError:
        switch error {
        case .invalid: return "invalid"
        case .denied: return "denied"
        case .expired: return "expired"
        case .mismatch: return "mismatch"
        case .notFound: return "not_found"
        case .ambiguous: return "ambiguous"
        case .closed: return "closed"
        case .timeout: return "timeout"
        case .crypto: return "crypto"
        case .io: return "io"
        case .engine(let status): return "status_\(status)"
        }
    case PeerError.denied: return "denied"
    default: return "invalid"
    }
}

func json(_ value: Any) throws -> Data {
    try JSONSerialization.data(withJSONObject: value, options: [.fragmentsAllowed])
}

func parse(_ data: Data) throws -> Any {
    try JSONSerialization.jsonObject(with: data, options: [.fragmentsAllowed])
}

func text(_ input: Object, _ name: String) throws -> String {
    guard let value = input[name] as? String else { throw DriverError(code: "invalid") }
    return value
}

func url(_ input: Object, _ name: String) throws -> URL {
    guard let value = URL(string: try text(input, name)) else { throw DriverError(code: "invalid") }
    return value
}

final class Driver: @unchecked Sendable {
    let key = MobilePeerIdentityKey()
    lazy var client = HandoffClient(identityKey: key, callbackURL: callback)
    lazy var responder = HandoffResponder(identityKey: key)
    let service: PeerService
    var server: PairedSessionServer?

    init() throws {
        service = try PeerService(
            descriptor: Descriptor(
                identity: identity,
                contracts: [Contract(name: "example.echo", version: "v1", operations: [Operation(name: "echo")])]
            ),
            authorize: { _ in },
            handler: { call in call.payload }
        )
    }

    func run(_ method: String, _ input: Object) async throws -> Any {
        switch method {
        case "key":
            return ["publicKey": key.publicKeyBase64URL]
        case "handoff.request":
            let request = try client.makeRequestURL(
                providerURL: provider,
                providerPublicKey: try text(input, "providerPublicKey"),
                targetIdentity: identity,
                contract: contract,
                operation: "echo",
                payload: try json(input["payload"] ?? NSNull()),
                lifetimeSeconds: 30
            )
            return ["url": request.url.absoluteString]
        case "handoff.respond":
            let caller = try text(input, "callerPublicKey")
            let reply = try await responder.handleRequest(
                url: try url(input, "url"),
                service: service,
                authorizeCaller: { context in
                    guard context.callbackURL == callback, context.publicKeyBase64URL == caller else {
                        throw MobilePeerError.denied
                    }
                },
                lifetimeSeconds: 30
            )
            return ["url": reply.absoluteString]
        case "handoff.receive":
            return ["payload": try parse(try client.receiveResponse(url: try url(input, "url")))]
        case "session.serve":
            server?.stop()
            let next = try PairedSessionServer(
                identityKey: key,
                service: service,
                expectedClientPublicKey: try text(input, "clientPublicKey"),
                lifetimeSeconds: 60
            )
            server = next
            return ["endpoint": try parse(try await next.start())]
        case "session.call":
            let session = try await PairedSessionClient.connect(
                endpointJSON: try json(input["endpoint"] ?? NSNull()),
                expectedServerPublicKey: try text(input, "serverPublicKey"),
                clientIdentityKey: key
            )
            defer { session.close() }
            let descriptor = try parse(try await session.descriptor())
            let request: Object = [
                "apiVersion": ExtGuest.apiVersion,
                "id": "interop-1",
                "plugin": ["id": identity.id, "revision": identity.revision],
                "contract": ["name": contract.name, "version": contract.version],
                "operation": "echo",
                "deadline": ISO8601DateFormatter().string(from: Date().addingTimeInterval(30)),
                "payload": input["payload"] ?? NSNull(),
            ]
            let response = try parse(try await session.call(request: try json(request))) as? Object
            return ["descriptor": descriptor, "payload": response?["payload"] ?? NSNull()]
        case "session.stop":
            server?.stop()
            server = nil
            return NSNull()
        default:
            throw DriverError(code: "unsupported")
        }
    }
}

@main
struct MobilePeerDriverMain {
    static func main() async throws {
        let driver = try Driver()
        defer { driver.server?.stop() }
        while let line = readLine() {
            var answer: Object
            do {
                guard let request = try parse(Data(line.utf8)) as? Object,
                      let method = request["method"] as? String else { throw DriverError(code: "invalid") }
                let result = try await driver.run(method, request["input"] as? Object ?? [:])
                answer = ["status": "ok", "result": result]
            } catch {
                answer = ["status": code(error), "error": "\(error)"]
            }
            FileHandle.standardOutput.write(try json(answer) + Data("\n".utf8))
        }
    }
}
