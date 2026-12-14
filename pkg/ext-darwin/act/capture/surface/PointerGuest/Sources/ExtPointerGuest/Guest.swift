import CryptoKit
import ExtPointerPeer
import ExtPluginGuest
import ExtPluginPeer
import Foundation

private final class ResultBox: @unchecked Sendable {
    let ready = DispatchSemaphore(value: 0)
    var result: Result<Data, Error>?
}

@main
struct ExtPointerGuest {
    static func main() async {
        guard CommandLine.arguments.count == 2, CommandLine.arguments[1] == "run" else { exit(2) }
        let selected = ProcessInfo.processInfo.environment["EXT_POINTER_DISPLAY_ID"] ?? ""
        let host = DisplayPointerHost { grant in
            guard !selected.isEmpty, grant.display.id == selected else {
                throw RemoteError(code: "denied", message: "display input was not approved by the owner")
            }
        }
        do {
            let binary = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[0]))
            let revision = SHA256.hash(data: binary).map { String(format: "%02x", $0) }.joined()
            let identity = Identity(id: "system.pointer.macos", revision: revision, version: "1.0.0")
            let service = try await host.makeService(identity: identity) { _ in }
            let descriptor = try JSONDecoder().decode(Descriptor.self, from: service.descriptorJSON())
            let guest = try Guest(descriptor: descriptor, maxCallMilliseconds: 5_000) { call in
                guard call.payload.count <= 16_384 else { throw RemoteError(code: "invalid", message: "pointer payload exceeds its bound") }
                let box = ResultBox()
                Task.detached {
                    do {
                        let clock = ISO8601DateFormatter(); clock.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
                        let request: [String: Any] = ["apiVersion": "ext.io.pc/v1", "id": call.id,
                            "plugin": try JSONSerialization.jsonObject(with: JSONEncoder().encode(identity)),
                            "contract": ["name": DisplayPointerHost.name, "version": DisplayPointerHost.version],
                            "operation": call.operation, "payload": try JSONSerialization.jsonObject(with: call.payload),
                            "deadline": clock.string(from: Date().addingTimeInterval(Double(call.remainingMilliseconds) / 1_000))]
                        let reply = try await service.invoke(JSONSerialization.data(withJSONObject: request))
                        guard let response = try JSONSerialization.jsonObject(with: reply) as? [String: Any] else {
                            throw RemoteError(code: "io", message: "invalid pointer reply")
                        }
                        if let error = response["error"] {
                            throw try JSONDecoder().decode(RemoteError.self, from: JSONSerialization.data(withJSONObject: error))
                        }
                        guard let payload = response["payload"] else { throw RemoteError(code: "io", message: "missing pointer reply") }
                        box.result = .success(try JSONSerialization.data(withJSONObject: payload, options: [.fragmentsAllowed]))
                    } catch { box.result = .failure(error) }
                    box.ready.signal()
                }
                box.ready.wait()
                guard let result = box.result else { throw RemoteError(code: "io", message: "missing pointer result") }
                return try result.get()
            }
            try await Task.detached { try JSONLine.serveStandardIO(guest) }.value
            try await host.close()
        } catch {
            try? await host.close()
            FileHandle.standardError.write(Data("pointer guest failed\n".utf8))
            exit(1)
        }
    }
}
