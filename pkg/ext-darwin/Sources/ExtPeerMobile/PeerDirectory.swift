import ExtGuest
import Foundation

/// `ext.peer.directory/v1` ([the peer directory](../../../../docs/peer-directory.md)): an app that
/// introduces the peers it knows to other apps. A directory is an ordinary peer serving `list`,
/// reached over any of the five transports; the consumer holds its own binding to it.
///
/// A directory introduces and does not vouch. What a consumer gets from `introductions` is an
/// observation: it records each record beside the ones it made first-hand, connects to the peer over
/// the record's own transport before first use (which holds the peer to the record's pins and
/// `descriptorDigest`), and puts it through the same review and consent as any peer.
/// `mobile.peer.select` never lets an introduced record stand in for a first-hand one.
public enum PeerDirectory {
    public static let contract = ContractRef(name: "ext.peer.directory", version: "v1")
    public static let operation = "list"
    /// A `list` request is at most this many bytes (`too_large`).
    public static let maxRequestBytes = 4096

    /// The `ext.peer.directory/v1` contract a directory's descriptor declares.
    public static var contractDeclaration: Contract {
        Contract(name: contract.name, version: contract.version, operations: [Operation(name: operation)])
    }

    /// The handler a directory serves `list` with. `directory` is the directory's own identity (JSON),
    /// in whose name every record is introduced; `records` returns the `MobilePeerBinding` records it
    /// knows, read on each call. `maxBytes` bounds the answer for a transport that carries little,
    /// such as a handoff. A bad request fails `invalid` or `too_large`, which the consumer sees; a bad
    /// record of the directory's own is its own fault and stays private.
    public static func handler(
        directory: Data,
        maxBytes: Int? = nil,
        records: @escaping @Sendable () throws -> [Data]
    ) -> Handler {
        { call in
            let request = call.payload.isEmpty || call.payload == Data("null".utf8) ? Data("{}".utf8) : call.payload
            guard request.count <= maxRequestBytes else {
                throw RemoteError(code: "too_large", message: "a list request is at most 4 KiB")
            }
            do {
                _ = try MobilePeerServices.validateDirectoryRequest(request)
            } catch {
                throw RemoteError(code: "invalid", message: "not an ext.peer.directory/v1 list request")
            }
            return try MobilePeerServices.answerDirectory(
                directory: directory, request: request, records: try records(), maxBytes: maxBytes)
        }
    }

    /// The records a directory's answer introduces, after the consumer's checks
    /// (`docs/peer-directory.md`, steps 1 to 3): `directory` is the identity of the consumer's own
    /// binding to the directory, never what the directory says about itself. The answer is taken or
    /// refused as a whole: `invalid` for a record that is not a valid binding or carries no
    /// `introducedBy`, `mismatch` for one introduced in another name or outside the filter.
    public static func introductions(from result: Data, directory: Data, request: Data) throws -> (records: [Data], truncated: Bool) {
        let checked = try MobilePeerServices.checkDirectoryResult(directory: directory, request: request, result: result)
        guard let object = try JSONSerialization.jsonObject(with: checked) as? [String: Any],
              let bindings = object["bindings"] as? [Any],
              let truncated = object["truncated"] as? Bool
        else { throw MobilePeerError.invalid }
        let records = try bindings.map { try JSONSerialization.data(withJSONObject: $0, options: [.sortedKeys]) }
        return (records, truncated)
    }
}
