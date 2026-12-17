import CryptoKit
import ExtAudioPeer
import ExtPluginGuest
import Foundation

@main struct AudioGuest {
    @MainActor static func main() async {
        guard CommandLine.arguments.dropFirst() == ["run"] else { exit(2) }
        do {
            let revision = try SHA256.hash(data: Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[0]),
                                                       options: .mappedIfSafe))
                .map { String(format: "%02x", $0) }.joined()
            let native = MacAudio()
            let grant = AudioGrant(capture: Set(native.endpoints.filter { $0.direction == .capture }.map(\.id)),
                                   playback: Set(native.endpoints.filter { $0.direction == .playback }.map(\.id)))
            let peer = try AudioPeer(identity: Identity(id: "system.audio.macos", revision: revision, version: "1.0.0"),
                                     endpoints: native.endpoints, grant: grant, directions: [.capture, .playback],
                                     authorize: { _ in throw RemoteError(code: "denied", message: "use the Ext host") }) {
                endpoint, limits, ended in try await native.open(endpoint, limits: limits, onEnd: ended)
            }
            let guest = try peer.servingGuest()
            let status: Int32 = await withCheckedContinuation { completion in
                DispatchQueue.global(qos: .userInitiated).async {
                    do {
                        try JSONLine.serveStandardIO(guest)
                        completion.resume(returning: 0)
                    } catch {
                        completion.resume(returning: 1)
                    }
                }
            }
            await peer.close()
            exit(status)
        } catch {
            FileHandle.standardError.write(Data("audio guest: startup failed\n".utf8))
            exit(1)
        }
    }
}
