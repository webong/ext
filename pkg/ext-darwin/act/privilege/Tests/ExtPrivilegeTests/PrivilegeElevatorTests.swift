import Foundation
import XCTest
@testable import ExtPrivilege

private final class StubExecutor: AuthorizationExecutor, @unchecked Sendable {
    var calls = 0
    var nextOutcome: PrivilegeOutcome

    init(nextOutcome: PrivilegeOutcome) {
        self.nextOutcome = nextOutcome
    }

    func execute(executablePath: String, arguments: [String], timeoutSeconds: TimeInterval) -> PrivilegeOutcome {
        calls += 1
        return nextOutcome
    }
}

final class PrivilegeElevatorTests: XCTestCase {
    private func makeTempBinary() throws -> (path: String, sha256: String) {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("ext-priv-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let bin = dir.appendingPathComponent("tool")
        try Data("#!/bin/sh\necho ok\n".utf8).write(to: bin)
        let sha = try PrivilegeValidation.sha256File(at: bin.path)
        return (bin.path, sha)
    }

    func testRejectsUnprivilegedOnlyOperations() throws {
        let (path, sha) = try makeTempBinary()
        defer { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }
        let stub = StubExecutor(nextOutcome: PrivilegeOutcome(resultCode: .ok, exitStatus: 0))
        let elevator = PrivilegeElevator(executor: stub)

        for op in ["inventory", "observe", "list", "programs"] {
            let req = PrivilegeRequest(
                callID: "call-1",
                packageID: "homebrew/brew",
                operation: op,
                packageDigest: sha,
                executablePath: path,
                expectedArtifactSHA256: sha
            )
            let res = elevator.elevate(req)
            XCTAssertEqual(res.resultCode, .denied)
            XCTAssertEqual(stub.calls, 0)
        }
    }

    func testRejectsDigestMismatchBeforeEscalation() throws {
        let (path, sha) = try makeTempBinary()
        defer { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }
        let stub = StubExecutor(nextOutcome: PrivilegeOutcome(resultCode: .ok, exitStatus: 0))
        let elevator = PrivilegeElevator(executor: stub)
        let wrong = String(repeating: "0", count: 64)
        let req = PrivilegeRequest(
            callID: "call-2",
            packageID: "homebrew/brew",
            operation: "install",
            packageDigest: sha,
            executablePath: path,
            expectedArtifactSHA256: wrong
        )
        let res = elevator.elevate(req)
        XCTAssertEqual(res.resultCode, .denied)
        XCTAssertEqual(stub.calls, 0)
    }

    func testSuccessAndDeclinedPromptPropagation() throws {
        let (path, sha) = try makeTempBinary()
        defer { try? FileManager.default.removeItem(atPath: (path as NSString).deletingLastPathComponent) }

        let okStub = StubExecutor(nextOutcome: PrivilegeOutcome(resultCode: .ok, exitStatus: 0, durationMs: 42, output: Data("done".utf8)))
        let req = PrivilegeRequest(
            callID: "call-3",
            packageID: "homebrew/brew",
            operation: "install",
            packageDigest: sha,
            executablePath: path,
            expectedArtifactSHA256: sha,
            arguments: ["--scope", "system"]
        )
        let okRes = PrivilegeElevator(executor: okStub).elevate(req)
        XCTAssertEqual(okRes.resultCode, .ok)
        XCTAssertEqual(okRes.exitStatus, 0)
        XCTAssertEqual(okStub.calls, 1)

        let declinedStub = StubExecutor(nextOutcome: PrivilegeOutcome(resultCode: .declined, exitStatus: -1, durationMs: 15))
        let declRes = PrivilegeElevator(executor: declinedStub).elevate(req)
        XCTAssertEqual(declRes.resultCode, .declined)
        XCTAssertEqual(declinedStub.calls, 1)
    }
}
