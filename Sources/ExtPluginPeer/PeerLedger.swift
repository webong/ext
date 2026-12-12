#if os(macOS)
import CExtLedger
import ExtPluginGuest
import Foundation

/// The Apple SDK links the ledger statically. Forward only the directory
/// operations requested by the C peer, leaving registration data opaque.
final class PeerLedger: @unchecked Sendable {
    private let handle: UInt64

    init(path: String) throws {
        guard path.hasPrefix("/"), !path.utf8.contains(0) else { throw PeerError.invalid }
        let config = try JSONEncoder().encode(["object": "store", "backend": "file", "path": path])
        var handle: UInt64 = 0
        let status = config.withUnsafeBytes { raw in
            ext_ledger_open(raw.bindMemory(to: CChar.self).baseAddress, raw.count, &handle)
        }
        guard status == Int32(EXT_LEDGER_OK.rawValue) else { throw PeerError.ledger(status) }
        self.handle = handle
    }

    deinit { ext_ledger_close(handle) }

    func forward(_ event: Data) throws -> Data {
        struct Request: Decodable { let operation: String }
        let operation = try JSONDecoder().decode(Request.self, from: event).operation
        guard ["peer_list", "peer_publish", "peer_withdraw"].contains(operation),
              let input = rawMember(in: Array(event), key: "input") else { throw PeerError.invalid }
        var out: UnsafeMutablePointer<CChar>?
        var size = 0
        let status = input.withUnsafeBytes { raw in
            ext_ledger_call(handle, operation, raw.bindMemory(to: CChar.self).baseAddress, raw.count, &out, &size)
        }
        defer { ext_ledger_free(out) }
        guard status == Int32(EXT_LEDGER_OK.rawValue) else { throw PeerError.ledger(status) }
        guard let out else { throw PeerError.invalid }
        return Data(bytes: out, count: size)
    }
}
#endif
