import Foundation
import XCTest
@testable import ExtDesktop

#if os(macOS) && canImport(Virtualization)
import Virtualization
#endif

private final class FakeMachine: DesktopMachine {
    let desktop = UUID().uuidString.lowercased()
    var isRunning = true
    var refusesToStop = false
    var stopped = false
    var asked: [(operation: String, request: [String: Any])] = []

    func call(contract: String, operation: String, request: Data, withinMS: Int64) throws -> Data {
        asked.append((operation, try JSONSerialization.jsonObject(with: request) as? [String: Any] ?? [:]))
        switch operation {
        case "create":
            return Data(#"{"desktop":"\#(desktop)","boundary":"process","displays":[{"id":"d","bounds":{"x":0,"y":0,"width":800,"height":600},"primary":true}],"features":{"capture":"available","pointer":"available","keyboard":"available","accessibility":"unsupported"}}"#.utf8)
        case "launch": return Data(#"{"pid":7,"process_start_id":"é"}"#.utf8)
        case "windows": throw CocoaError(.fileNoSuchFile)
        default: return Data("nonsense".utf8)
        }
    }

    func stop() throws {
        if refusesToStop { throw DesktopError.timeout("the machine did not stop") }
        stopped = true
        isRunning = false
    }
}

private final class FakeBackend: DesktopBackend {
    let boundary = "kernel"
    let maxDesktops: Int
    var opened: [FakeMachine] = []
    var sizes: [DesktopSize] = []
    var refusal: DesktopError?
    init(maxDesktops: Int) { self.maxDesktops = maxDesktops }
    func open(size: DesktopSize, withinMS: Int64) throws -> DesktopMachine {
        if let refusal { throw refusal }
        sizes.append(size)
        opened.append(FakeMachine())
        return opened.last!
    }
}

/// What crosses between Swift and `lib/surface`. The rules themselves are tested there.
final class DesktopsTests: XCTestCase {
    private let create = #"{"width":800,"height":600,"scale":2,"timeout_ms":60000}"#

    private func call(_ desktops: Desktops, _ operation: String, _ request: String, contract: String = Desktops.desktopContract) throws -> [String: Any] {
        let answer = try desktops.call(contract: contract, operation: operation, request: Data(request.utf8), withinMS: 5_000)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: answer) as? [String: Any])
    }

    private func assertError<T>(_ code: String, _ message: String? = nil, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) {
            XCTAssertEqual(($0 as? DesktopError)?.code, code, line: line)
            if let message { XCTAssertEqual(($0 as? DesktopError)?.message, message, line: line) }
        }
    }

    func testCallsReachTheMachine() throws {
        let backend = FakeBackend(maxDesktops: 2)
        let desktops = try Desktops(backend: backend, variable: { ["LANG": "é", "EMPTY": "", "SECRET": "no"][$0] })
        let made = try call(desktops, "create", create)
        let machine = try XCTUnwrap(backend.opened.first)
        XCTAssertEqual(backend.sizes, [DesktopSize(width: 800, height: 600, scale: 2)])
        XCTAssertEqual(made["desktop"] as? String, machine.desktop)
        XCTAssertEqual(made["boundary"] as? String, "kernel", "the backend knows the boundary, not the guest")
        let handle = #""desktop":"\#(machine.desktop)""#

        let launched = try call(desktops, "launch", "{\(handle),\"argv\":[\"a\"],\"environment\":[\"LANG\",\"EMPTY\",\"UNSET\"],\"timeout_ms\":1000}")
        XCTAssertEqual(launched["process_start_id"] as? String, "é")
        XCTAssertEqual(machine.asked.last?.request["values"] as? [String: String], ["LANG": "é", "EMPTY": ""])

        assertError("unavailable") { try call(desktops, "windows", "{\(handle),\"limit\":1}") }
        assertError("invalid") { try call(desktops, "windows", "{\(handle),\"limit\":0}") }
        assertError("invalid") { try call(desktops, "create", "") }
        assertError("unsupported") { try call(desktops, "fly", "{}") }
        assertError("unavailable") { try call(desktops, "endpoints", "{}", contract: Desktops.mediaContract) }

        machine.isRunning = false
        XCTAssertEqual(try call(desktops, "describe", "{\(handle)}")["state"] as? String, "ended")
    }

    func testStoppingAndLimits() throws {
        let backend = FakeBackend(maxDesktops: 1)
        let desktops = try Desktops(backend: backend)
        backend.refusal = .denied("no entitlement")
        assertError("denied", "no entitlement") { try call(desktops, "create", create) }
        backend.refusal = nil
        _ = try call(desktops, "create", create)
        weak var first = backend.opened[0]
        let handle = #"{"desktop":"\#(backend.opened[0].desktop)"}"#
        first?.refusesToStop = true
        assertError("timeout", "the machine did not stop") { try call(desktops, "destroy", handle) }
        assertError("limit") { try call(desktops, "create", create) }
        first?.refusesToStop = false
        _ = try call(desktops, "destroy", handle)
        backend.opened.removeAll()
        XCTAssertNil(first, "a stopped machine is let go")
        assertError("stale") { try call(desktops, "describe", handle) }

        _ = try call(desktops, "create", create)
        desktops.destroyAll()
        XCTAssertTrue(backend.opened[0].stopped)
        assertError("unavailable") { try call(desktops, "create", create) }
    }

#if os(macOS) && canImport(Virtualization)
    func testVirtualizationErrorMapping() {
        let limitErr = NSError(domain: VZErrorDomain, code: VZError.Code.virtualMachineLimitExceeded.rawValue)
        XCTAssertEqual(mapVirtualizationError(limitErr).code, "limit")

        let canceledErr = NSError(domain: VZErrorDomain, code: VZError.Code.operationCancelled.rawValue)
        XCTAssertEqual(mapVirtualizationError(canceledErr).code, "canceled")

        let invalidErr = NSError(domain: VZErrorDomain, code: VZError.Code.invalidVirtualMachineConfiguration.rawValue)
        XCTAssertEqual(mapVirtualizationError(invalidErr).code, "invalid")
    }

    func testLinuxVirtualizationConfigurationValidatesOnSupportedHost() throws {
        guard VirtualizationVMBackend.isSupported else {
            throw XCTSkip("Virtualization.framework unsupported on this host")
        }
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("ext-vz-test-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let kernel = dir.appendingPathComponent("vmlinuz")
        let disk = dir.appendingPathComponent("disk.img")
        try Data(repeating: 0, count: 4096).write(to: kernel)
        try Data(repeating: 0, count: 1024 * 1024).write(to: disk)

        let backend = VirtualizationVMBackend(imageConfig: .linux(kernelURL: kernel, diskURL: disk))
        XCTAssertEqual(VirtualizationVMBackend(imageConfig: .macOS(bundleDirectory: dir)).maxDesktops, 2, "Apple's licence")
        do {
            let config = try backend.makeConfiguration(size: DesktopSize(width: 1280, height: 800, scale: 1), diskURL: disk)
            // The guest needs no display or input device of the VM.
            XCTAssertTrue(config.graphicsDevices.isEmpty && config.keyboards.isEmpty && config.pointingDevices.isEmpty)
            XCTAssertEqual((config.bootLoader as? VZLinuxBootLoader)?.commandLine.hasSuffix(" ext.port=5001"), true)
            XCTAssertEqual(config.socketDevices.count, 1)
            XCTAssertEqual(config.storageDevices.count, 1)
        } catch let error as DesktopError where error.code == "denied" {
            // Unentitled `swift test` runners lack com.apple.security.virtualization; verify
            // missing entitlement maps cleanly to `denied`, never `invalid`.
            XCTAssertTrue(error.message.localizedCaseInsensitiveContains("entitlement"))
        }
    }
#endif
}
