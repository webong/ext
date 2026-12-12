#if os(macOS)
import Dispatch
import ExtPluginGuest
import Foundation

extension PeerError {
    init(native code: String) {
        switch code {
        case "invalid": self = .invalid
        case "not_found": self = .notFound
        case "ambiguous": self = .ambiguous
        case "mismatch": self = .mismatch
        case "denied": self = .denied
        case "closed", "canceled": self = .closed
        case "timeout": self = .timeout
        default: self = .unavailable
        }
    }

    static func translating<T>(_ work: () throws -> T) throws -> T {
        do { return try work() }
        catch let error as LivePeerError { throw PeerError(native: error.code) }
    }
}

/// The C worker owns all I/O. A binding drains requests on a separate queue
/// so neither the app's actor nor Swift's cooperative executor blocks in C.
enum PeerWork {
    static func run<T: Sendable>(_ work: @escaping @Sendable (PeerLifetime) throws -> T) async throws -> T {
        let cancellation = PeerLifetime()
        return try await withTaskCancellationHandler {
            try Task.checkCancellation()
            let result: T = try await withCheckedThrowingContinuation { continuation in
                DispatchQueue.global().async {
                    continuation.resume(with: Result {
                        try PeerError.translating { try work(cancellation) }
                    })
                }
            }
            try Task.checkCancellation()
            return result
        } onCancel: {
            cancellation.close()
        }
    }
}

struct PeerEvent: Sendable {
    let ticket: UInt64
    let kind: String
    let data: Data
}

extension LivePeer {
    // Take a single event so a request or reply can pass through as raw
    // JSON. Converting an application payload to NSNumber can lose precision.
    func nextEvent(timeout: Int) throws -> PeerEvent? {
        struct Header: Decodable { let ticket: UInt64, kind: String }
        let batch = try call("events", Self.encode(["timeout_ms": timeout, "max": 1]))
        let headers = try JSONDecoder().decode([Header].self, from: batch)
        guard let header = headers.first else { return nil }
        guard headers.count == 1, header.ticket != 0,
              let data = rawMember(in: Array(batch.dropFirst().dropLast()), key: "data")
        else { throw PeerError.unavailable }
        return PeerEvent(ticket: header.ticket, kind: header.kind, data: Data(data))
    }

    func resolve(_ ticket: UInt64, payload: Data = Data("null".utf8)) throws {
        let reply = Data("{\"ticket\":\(ticket),\"payload\":".utf8) + payload + Data("}".utf8)
        _ = try call("answer", reply)
    }

    func reject(_ ticket: UInt64) {
        try? answer(["ticket": ticket, "error": ["code": "denied", "message": "peer request denied"]])
    }

    func forward(_ event: PeerEvent, to ledger: PeerLedger) throws {
        guard event.kind == "peer_directory" else { throw PeerError.invalid }
        do {
            try resolve(event.ticket, payload: ledger.forward(event.data))
        } catch {
            reject(event.ticket)
            throw error
        }
    }

    /// Drain the same queue during startup, service and shutdown. An early
    /// consumer can request review as soon as the C worker publishes.
    func wait(for target: String, pollMilliseconds: Int = 5, check: () throws -> Void = {},
              handle: (PeerEvent) throws -> Void) throws -> Data {
        struct Status: Decodable { let state: String, code: String }
        while true {
            try check()
            let data = try call("status")
            let status = try JSONDecoder().decode(Status.self, from: data)
            guard status.code == "ok" else { throw PeerError(native: status.code) }
            if status.state == target { return data }
            if status.state == "closed" || status.state == "failed" { throw PeerError.closed }
            if let event = try nextEvent(timeout: pollMilliseconds) { try handle(event) }
        }
    }

    static func exchange(_ config: [String: Any], input: Data, ledger: PeerLedger,
                         check: () throws -> Void = {}) throws -> Data {
        try check()
        let peer = try LivePeer(configuration: config)
        defer { peer.close() }
        _ = try peer.call("start", input)
        let status = try peer.wait(for: "done", check: check) { try peer.forward($0, to: ledger) }
        guard let result = rawMember(in: Array(status), key: "result") else { throw PeerError.invalid }
        return Data(result)
    }
}
#endif
