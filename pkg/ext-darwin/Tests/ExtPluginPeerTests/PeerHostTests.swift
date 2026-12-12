#if os(macOS)
import ExtPluginGuest
import ExtPluginPeer
import Foundation
import XCTest

final class PeerHostTests: XCTestCase {
    private let identity = Identity(id: "test/swift-peer", revision: "fixture-1")
    private let contract = ContractRef(name: "test.peer", version: "v1")

    private var descriptor: Descriptor {
        Descriptor(identity: identity, contracts: [
            Contract(name: contract.name, version: contract.version,
                     operations: [Operation(name: "read"), Operation(name: "write"), Operation(name: "private")]),
        ])
    }

    private func hosts() throws -> (PeerHost, PeerHost) {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: false,
                                                attributes: [.posixPermissions: 0o700])
        addTeardownBlock { try FileManager.default.removeItem(at: directory) }
        let path = directory.appendingPathComponent("ledger").path
        return try (PeerHost(ledgerPath: path), PeerHost(ledgerPath: path))
    }

    func testSelectionAdmissionAndDetach() async throws {
        let (publisher, consumer) = try hosts()
        let service = try PeerService(descriptor: descriptor, authorize: { request in
            guard request.operation == "read" else { throw PeerError.denied }
        }, handler: { _ in Data("42".utf8) })
        let first = try publisher.publish(service)
        defer { try? first.withdraw() }
        let second = try publisher.publish(service)
        defer { try? second.withdraw() }

        do {
            _ = try await consumer.connect(identity: identity, contract: contract, operations: ["read"])
            XCTFail("accepted ambiguous selection")
        } catch PeerError.ambiguous {}

        var wrong = descriptor
        wrong.contracts[0].operations.removeLast()
        do {
            _ = try await consumer.connect(identity: identity, contract: contract, operations: ["read"],
                                           sessionID: first.sessionID, expectedDescriptor: wrong)
            XCTFail("accepted a mismatched reviewed descriptor")
        } catch PeerError.mismatch {}

        let session = try await consumer.connect(identity: identity, contract: contract, operations: ["read", "write"],
                                                 sessionID: first.sessionID, expectedDescriptor: descriptor)
        let initial = try await session.call("read")
        XCTAssertEqual(initial, Data("42".utf8))
        do {
            _ = try await session.call("write")
            XCTFail("accepted an operation denied by the publisher")
        } catch let error as RemoteError {
            XCTAssertEqual(error.code, "denied")
        }
        do {
            _ = try await session.call("private")
            XCTFail("accepted an operation outside the consumer's selection")
        } catch PeerError.denied {}

        session.close()
        do {
            _ = try await session.call("read")
            XCTFail("accepted a call on a detached session")
        } catch PeerError.closed {}
        let remaining = try await consumer.connect(identity: identity, contract: contract, operations: ["read"],
                                                   sessionID: second.sessionID, expectedDescriptor: descriptor)
        defer { remaining.close() }
        try first.withdraw()
        let afterDetach = try await remaining.call("read")
        XCTAssertEqual(afterDetach, Data("42".utf8))
        try second.withdraw()
        do {
            _ = try await remaining.call("read")
            XCTFail("accepted a call on a withdrawn publication")
        } catch PeerError.notFound {}
    }

    func testDroppingPublicationWithdrawsWithoutClosingService() throws {
        let (publisher, consumer) = try hosts()
        let service = try PeerService(descriptor: descriptor, authorize: { _ in }, handler: { $0.payload })
        var publication: PeerPublication? = try publisher.publish(service)
        weak var owner = publication
        let sessionID = try XCTUnwrap(publication?.sessionID)
        XCTAssertEqual(try consumer.discover().map(\.sessionID), [sessionID])

        publication = nil
        XCTAssertNil(owner, "the event pump retained the publication")
        XCTAssertTrue(try consumer.discover().isEmpty)
        let replacement = try publisher.publish(service)
        defer { try? replacement.withdraw() }
        XCTAssertNotEqual(replacement.sessionID, sessionID)
    }

    func testRenewalKeepsPinUntilServiceCloses() async throws {
        let (publisher, consumer) = try hosts()
        let service = try PeerService(descriptor: descriptor, authorize: { _ in }, handler: { $0.payload })
        let publication = try publisher.publish(service)
        defer { try? publication.withdraw() }
        let initial = try XCTUnwrap(consumer.discover().first)
        let session = try await consumer.connect(identity: identity, contract: contract, operations: ["read"],
                                                 sessionID: initial.sessionID, expectedDescriptor: descriptor)
        defer { session.close() }

        // No client activity during the full initial three-second lease.
        try await Task.sleep(nanoseconds: 3_200_000_000)
        XCTAssertEqual(try consumer.discover(), [initial])
        // The event bridge must preserve the caller's JSON numbers as text.
        let payload = Data("[1.10,123456789012345678901234567890]".utf8)
        let result = try await session.call("read", payload: payload)
        XCTAssertEqual(result, payload)

        service.close()
        let deadline = DispatchTime.now() + .seconds(2)
        while DispatchTime.now() < deadline {
            if try consumer.discover().isEmpty {
                try publication.withdraw()
                return
            }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        XCTFail("the publisher kept renewing a closed service")
    }

    func testClosingServiceDuringApprovalPreventsDispatch() async throws {
        let (publisher, consumer) = try hosts()
        let entered = expectation(description: "owner is considering the request")
        let (gate, release) = AsyncStream<Void>.makeStream()
        let service = try PeerService(descriptor: descriptor, authorize: { _ in
            entered.fulfill()
            for await _ in gate {}
        }, handler: { _ in
            XCTFail("a closed service dispatched the approved request")
            return Data()
        })
        let publication = try publisher.publish(service)
        defer { try? publication.withdraw() }
        let session = try await consumer.connect(identity: identity, contract: contract, operations: ["write"])
        defer { session.close() }

        let pending = Task { try await session.call("write") }
        await fulfillment(of: [entered], timeout: 2)
        service.close()
        release.finish()
        do {
            _ = try await pending.value
            XCTFail("accepted a request after service closure")
        } catch PeerError.denied, PeerError.closed, PeerError.notFound {}
    }

    func testCancellingOneExchangeLeavesOtherCallsLive() async throws {
        let (publisher, consumer) = try hosts()
        let entered = expectation(description: "first call reached the handler")
        let cancelled = expectation(description: "client detached before the handler returned")
        let (gate, release) = AsyncStream<Void>.makeStream()
        let service = try PeerService(descriptor: descriptor, authorize: { _ in }, handler: { call in
            if call.operation == "write" {
                entered.fulfill()
                for await _ in gate {}
            }
            return call.payload
        })
        let publication = try publisher.publish(service)
        defer { try? publication.withdraw() }
        let session = try await consumer.connect(identity: identity, contract: contract, operations: ["read", "write"])
        defer { session.close() }
        defer { release.finish() }

        let pending = Task {
            defer { cancelled.fulfill() }
            do {
                _ = try await session.call("write")
                XCTFail("cancelled exchange returned a value")
            } catch is CancellationError {
            } catch {
                XCTFail("unexpected cancellation error: \(error)")
            }
        }
        await fulfillment(of: [entered], timeout: 2)
        pending.cancel()
        await fulfillment(of: [cancelled], timeout: 2)
        let result = try await session.call("read", payload: Data("42".utf8))
        XCTAssertEqual(result, Data("42".utf8))
        release.finish()
        await pending.value
    }

    func testWithdrawalCancelsPendingApprovalWithoutClosingService() async throws {
        let (publisher, consumer) = try hosts()
        let entered = expectation(description: "approval pending")
        let cancelled = expectation(description: "withdrawal cancelled approval")
        let (gate, release) = AsyncStream<Void>.makeStream()
        defer { release.finish() }
        let service = try PeerService(descriptor: descriptor, authorize: { call in
            guard call.operation == "write" else { return }
            entered.fulfill()
            for await _ in gate {}
            if Task.isCancelled { cancelled.fulfill() }
        }, handler: { call in
            XCTAssertEqual(call.operation, "read")
            return Data("42".utf8)
        })
        let publication = try publisher.publish(service)
        let session = try await consumer.connect(identity: identity, contract: contract, operations: ["write"])
        defer { session.close() }
        let pending = Task { try await session.call("write") }
        await fulfillment(of: [entered], timeout: 2)
        try publication.withdraw()
        await fulfillment(of: [cancelled], timeout: 2)
        if case .success = await pending.result { XCTFail("dispatched after withdrawal") }
        XCTAssertTrue(try consumer.discover().isEmpty)

        let replacement = try publisher.publish(service)
        defer { try? replacement.withdraw() }
        let fresh = try await consumer.connect(identity: identity, contract: contract, operations: ["read"])
        defer { fresh.close() }
        let value = try await fresh.call("read")
        XCTAssertEqual(value, Data("42".utf8))
    }
}
#endif
