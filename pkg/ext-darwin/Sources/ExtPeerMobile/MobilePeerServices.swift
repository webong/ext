import CExtPledge
import Foundation

/// Errors from mobile handoff, durable bindings, App Group IPC, paired sessions,
/// and policy-filtered peer selection. Never embeds secrets, tokens, or URLs.
public enum MobilePeerError: Error, Equatable, Sendable {
    case invalid
    case denied
    case expired
    case mismatch
    case notFound
    case ambiguous
    case closed
    case timeout
    case crypto
    case io
    case engine(Int32)

    static func fromStatus(_ status: ext_pledge_status) -> MobilePeerError {
        switch status {
        case ext_pledge_status(EXT_PLEDGE_INVALID): return .invalid
        case ext_pledge_status(EXT_PLEDGE_DENIED): return .denied
        case ext_pledge_status(EXT_PLEDGE_EXPIRED): return .expired
        case ext_pledge_status(EXT_PLEDGE_MISMATCH): return .mismatch
        case ext_pledge_status(EXT_PLEDGE_NOT_FOUND): return .notFound
        case ext_pledge_status(EXT_PLEDGE_AMBIGUOUS): return .ambiguous
        case ext_pledge_status(EXT_PLEDGE_CLOSED): return .closed
        case ext_pledge_status(EXT_PLEDGE_TIMEOUT): return .timeout
        case ext_pledge_status(EXT_PLEDGE_IO): return .io
        default: return .engine(status)
        }
    }
}

/// Thin wrappers over the pure C services in `lib/pledge/src/services.c`.
public enum MobilePeerServices {
    public static func call(_ operation: String, input: Data) throws -> Data {
        var out = ext_pledge_buffer(data: nil, len: 0)
        defer { ext_pledge_buffer_free(&out) }
        let status: ext_pledge_status = input.withUnsafeBytes { raw in
            ext_pledge_services_call(operation, raw.bindMemory(to: UInt8.self).baseAddress, raw.count, &out)
        }
        guard status == ext_pledge_status(EXT_PLEDGE_OK) else {
            throw MobilePeerError.fromStatus(status)
        }
        guard let data = out.data else { return Data("null".utf8) }
        return Data(bytes: data, count: out.len)
    }

    public static func validateHandoffOuter(_ envelope: Data, policy: Data? = nil) throws -> Data {
        var input = Data(#"{"envelope":"#.utf8)
        input.append(envelope)
        if let policy {
            input.append(Data(#","policy":"#.utf8))
            input.append(policy)
        }
        input.append(UInt8(ascii: "}"))
        return try call("handoff.outer.validate", input: input)
    }

    public static func validateHandoffRequest(_ request: Data, descriptor: Data? = nil, policy: Data? = nil) throws -> Data {
        var input = Data(#"{"request":"#.utf8)
        input.append(request)
        if let descriptor {
            input.append(Data(#","descriptor":"#.utf8))
            input.append(descriptor)
        }
        if let policy {
            input.append(Data(#","policy":"#.utf8))
            input.append(policy)
        }
        input.append(UInt8(ascii: "}"))
        return try call("handoff.request.validate", input: input)
    }

    public static func validateHandoffResponse(
        _ response: Data,
        requestID: String,
        nonce: String,
        expectedDescriptorDigest: String? = nil,
        policy: Data? = nil
    ) throws -> Data {
        var fields: [String: Any] = [
            "requestID": requestID,
            "nonce": nonce,
        ]
        if let expectedDescriptorDigest {
            fields["expectedDescriptorDigest"] = expectedDescriptorDigest
        }
        let header = try JSONSerialization.data(withJSONObject: fields, options: [])
        guard var input = String(data: header, encoding: .utf8)?.data(using: .utf8), !input.isEmpty else {
            throw MobilePeerError.invalid
        }
        input.removeLast()
        input.append(Data(#","response":"#.utf8))
        input.append(response)
        if let policy {
            input.append(Data(#","policy":"#.utf8))
            input.append(policy)
        }
        input.append(UInt8(ascii: "}"))
        return try call("handoff.response.validate", input: input)
    }

    public static func validateBinding(_ binding: Data) throws -> Data {
        try call("mobile.peer.binding.validate", input: binding)
    }

    public static func selectPeer(candidates: [Data], requirement: Data, policy: Data? = nil) throws -> Data {
        var input = Data(#"{"candidates":["#.utf8)
        for (idx, candidate) in candidates.enumerated() {
            if idx > 0 { input.append(UInt8(ascii: ",")) }
            input.append(candidate)
        }
        input.append(Data(#"],"requirement":"#.utf8))
        input.append(requirement)
        if let policy {
            input.append(Data(#","policy":"#.utf8))
            input.append(policy)
        }
        input.append(UInt8(ascii: "}"))
        return try call("mobile.peer.select", input: input)
    }

    /// An `ext.peer.directory/v1` `list` request, validated.
    public static func validateDirectoryRequest(_ request: Data) throws -> Data {
        try call("peer.directory.request.validate", input: request)
    }

    /// The directory's answer to `request` from the records it holds, each introduced in the name of
    /// `directory` (its own identity), up to the request's limit and, with `maxBytes`, as many as fit.
    public static func answerDirectory(directory: Data, request: Data, records: [Data], maxBytes: Int? = nil) throws -> Data {
        var input = Data(#"{"directory":"#.utf8)
        input.append(directory)
        input.append(Data(#","request":"#.utf8))
        input.append(request)
        input.append(Data(#","bindings":["#.utf8))
        for (idx, record) in records.enumerated() {
            if idx > 0 { input.append(UInt8(ascii: ",")) }
            input.append(record)
        }
        input.append(UInt8(ascii: "]"))
        if let maxBytes {
            input.append(Data(#","maxBytes":\#(maxBytes)"#.utf8))
        }
        input.append(UInt8(ascii: "}"))
        return try call("peer.directory.answer", input: input)
    }

    /// The consumer's checks of a directory's answer (`docs/peer-directory.md`, steps 1 to 3), where
    /// `directory` is the identity of the consumer's own binding to the directory.
    public static func checkDirectoryResult(directory: Data, request: Data, result: Data) throws -> Data {
        var input = Data(#"{"directory":"#.utf8)
        input.append(directory)
        input.append(Data(#","request":"#.utf8))
        input.append(request)
        input.append(Data(#","result":"#.utf8))
        input.append(result)
        input.append(UInt8(ascii: "}"))
        return try call("peer.directory.result.check", input: input)
    }
}

enum MobilePeerEncoding {
    static func base64URLEncode(_ data: Data) -> String {
        data.base64EncodedString()
            .replacingOccurrences(of: "+", with: "-")
            .replacingOccurrences(of: "/", with: "_")
            .replacingOccurrences(of: "=", with: "")
    }

    static func base64URLDecode(_ text: String) -> Data? {
        guard !text.isEmpty else { return Data() }
        for scalar in text.unicodeScalars {
            let v = scalar.value
            let ok = (v >= 0x41 && v <= 0x5A) || (v >= 0x61 && v <= 0x7A) ||
                (v >= 0x30 && v <= 0x39) || v == 0x2D || v == 0x5F
            if !ok { return nil }
        }
        var padded = text
            .replacingOccurrences(of: "-", with: "+")
            .replacingOccurrences(of: "_", with: "/")
        let rem = padded.count % 4
        if rem == 1 { return nil }
        if rem > 0 { padded.append(String(repeating: "=", count: 4 - rem)) }
        return Data(base64Encoded: padded)
    }

    static func sha256Hex(_ data: Data) -> String {
        var digest = [UInt8](repeating: 0, count: 32)
        _ = data.withUnsafeBytes { raw in
            ext_pledge_sha256(raw.bindMemory(to: UInt8.self).baseAddress, raw.count, &digest)
        }
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    static func randomBytes(_ count: Int) -> Data {
        var bytes = [UInt8](repeating: 0, count: count)
        for i in 0..<count {
            bytes[i] = UInt8.random(in: 0...255)
        }
        return Data(bytes)
    }

    static func rfc3339(_ date: Date) -> String {
        let formatter = ISO8601DateFormatter()
        formatter.formatOptions = [.withInternetDateTime]
        formatter.timeZone = TimeZone(secondsFromGMT: 0)
        return formatter.string(from: date)
    }

    static func uint32BE(_ value: UInt32) -> Data {
        var be = value.bigEndian
        return withUnsafeBytes(of: &be) { Data($0) }
    }

    static func readUInt32BE(_ data: Data) -> UInt32 {
        precondition(data.count == 4)
        let b = [UInt8](data)
        return (UInt32(b[0]) << 24) | (UInt32(b[1]) << 16) | (UInt32(b[2]) << 8) | UInt32(b[3])
    }

    static func uint64BE(_ value: UInt64) -> Data {
        var be = value.bigEndian
        return withUnsafeBytes(of: &be) { Data($0) }
    }
}
