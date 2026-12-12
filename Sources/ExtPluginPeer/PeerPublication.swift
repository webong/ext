#if os(macOS)
import Dispatch
import ExtPluginGuest
import Foundation

/// An app-owned publication. Withdrawal and deinitialization both wait for
/// the native worker to release its lease and listening socket.
public final class PeerPublication: Sendable {
    public let sessionID: String
    private let server: PeerServer

    init(service: PeerService, ledger: PeerLedger) throws {
        let server = try PeerServer(service: service, ledger: ledger)
        sessionID = try server.start()
        self.server = server
    }

    deinit { try? withdraw() }

    public func withdraw() throws {
        try PeerError.translating { try server.withdraw() }
    }
}

// The drain loop retains this state, never the public owner. Application code
// runs in separate tasks so a suspended approval cannot block lease events.
private final class PeerServer: @unchecked Sendable {
    private let peer: LivePeer
    private let service: PeerService
    private let ledger: PeerLedger
    private let done = DispatchGroup()
    private let lock = NSLock()
    private var stopping = false
    private var tasks: [UInt64: Task<Void, Never>] = [:]
    private var failure: Error? // Written by the drain loop before done.leave().

    init(service: PeerService, ledger: PeerLedger) throws {
        let descriptor: [String: Any] = try LivePeer.decode(service.descriptorJSON())
        peer = try LivePeer(configuration: ["mode": "server", "namespace": "ext.peer", "descriptor": descriptor])
        self.service = service
        self.ledger = ledger
    }

    func start() throws -> String {
        do {
            try peer.start()
            let status = try peer.wait(for: "ready", handle: handle)
            let ready: [String: Any] = try LivePeer.decode(status)
            guard let ad = ready["advertisement"] as? [String: Any],
                  let session = ad["session"] as? [String: String], let id = session["id"]
            else { throw PeerError.invalid }
            done.enter()
            DispatchQueue.global().async { [self] in
                defer {
                    cancelInvocations()
                    peer.close()
                    done.leave()
                }
                do {
                    _ = try peer.wait(for: "closed", pollMilliseconds: 50, handle: handle)
                } catch PeerError.denied where service.isClosed {
                    // Closing a service intentionally declines the next renewal.
                } catch {
                    failure = error
                }
            }
            return id
        } catch {
            cancelInvocations()
            peer.close()
            throw error
        }
    }

    func withdraw() throws {
        cancelInvocations()
        do { try peer.stop() }
        catch let error as LivePeerError where ["closed", "not_found"].contains(error.code) {}
        done.wait()
        if let failure { throw failure }
    }

    private func cancelInvocations() {
        lock.lock()
        stopping = true
        let pending = tasks
        tasks.removeAll()
        lock.unlock()
        for (ticket, task) in pending {
            task.cancel()
            peer.reject(ticket)
        }
    }

    private func handle(_ event: PeerEvent) throws {
        do {
            switch event.kind {
            case "peer_directory":
                try peer.forward(event, to: ledger)
            case "peer_review", "peer_renew":
                if service.isClosed {
                    peer.reject(event.ticket)
                    return
                }
                try peer.resolve(event.ticket)
            case "peer_invoke":
                try invoke(event)
            default:
                peer.reject(event.ticket)
            }
        } catch let error as LivePeerError where error.code == "not_found" {
            // The native deadline expired while this ticket was queued.
        }
    }

    private func invoke(_ event: PeerEvent) throws {
        struct Invocation: Decodable { let deadline_ms: Int64 }
        let deadline = try JSONDecoder().decode(Invocation.self, from: event.data).deadline_ms
        let remaining = deadline - Int64(Date().timeIntervalSince1970 * 1_000)
        let ticket = event.ticket
        guard remaining > 0, let request = rawMember(in: Array(event.data), key: "request") else {
            peer.reject(ticket)
            return
        }
        lock.lock()
        guard !stopping else {
            lock.unlock()
            peer.reject(ticket)
            return
        }
        tasks[ticket] = Task.detached { [weak self, service, peer] in
            defer { self?.finish(ticket) }
            do {
                let response = try await service.invoke(Data(request), deadlineMilliseconds: deadline) {
                    try Task.checkCancellation()
                    guard Int64(Date().timeIntervalSince1970 * 1_000) < deadline else { throw PeerError.timeout }
                }
                try peer.resolve(ticket, payload: response)
            } catch {
                peer.reject(ticket)
            }
        }
        lock.unlock()
        DispatchQueue.global().asyncAfter(deadline: .now() + .milliseconds(Int(remaining))) { [weak self] in
            self?.finish(ticket)?.cancel()
        }
    }

    @discardableResult
    private func finish(_ ticket: UInt64) -> Task<Void, Never>? {
        lock.lock()
        defer { lock.unlock() }
        return tasks.removeValue(forKey: ticket)
    }
}
#endif
