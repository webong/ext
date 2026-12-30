import Foundation
import XCTest
@testable import ExtDesktop

#if os(macOS) && canImport(Virtualization)
import Virtualization
#endif

private final class FakeVMInstance: DesktopVMInstance {
    let guestOS: DesktopGuestOS
    let desktop: String
    let boundary = "kernel"
    var state: DesktopState = .running
    let displays: [DesktopDisplayInfo]
    let features: DesktopFeatures
    let events: DesktopEventLog
    var launched: [([String], [String: String])] = []
    var fakeWindows: [DesktopWindow] = []
    var stopped = false
    var refusesToStop = false
    var answers: [String: String] = [:]
    var forwarded: [String] = []

    init(spec: DesktopVMSpec, eventCapacity: Int = 8) {
        self.desktop = UUID().uuidString.lowercased()
        self.guestOS = spec.guestOS
        self.displays = [
            DesktopDisplayInfo(
                id: "display:0",
                bounds: DesktopBounds(x: 0, y: 0, width: spec.width, height: spec.height),
                scale: spec.scale,
                primary: true
            ),
        ]
        self.features = DesktopFeatures(
            capture: "available",
            pointer: "available",
            keyboard: "available",
            accessibility: spec.guestOS == .macOS ? "available" : "unsupported",
            inputKinds: [
                "pointer-move", "pointer-click", "pointer-drag",
                "pointer-scroll", "keyboard-text", "keyboard-key",
            ]
        )
        self.events = DesktopEventLog(capacity: eventCapacity)
    }

    func launch(argv: [String], environment: [String: String], timeoutMS: Int64, withinMS: Int64) throws -> DesktopLaunchResponse {
        launched.append((argv, environment))
        return DesktopLaunchResponse(pid: 4242, processStartID: "vm-gen-1")
    }

    func currentState(withinMS: Int64) -> DesktopState { state }

    func windows(limit: Int, withinMS: Int64) throws -> [DesktopWindow] {
        Array(fakeWindows.prefix(limit))
    }

    func wait(after: String, events: [String], limit: Int, timeoutMS: Int64, withinMS: Int64) throws -> DesktopWaitResponse {
        try self.events.read(after: after, kinds: Set(events), limit: limit)
    }

    func forward(contract: String, operation: String, payload: Data, withinMS: Int64) throws -> Data {
        forwarded.append(operation)
        return Data((answers[operation] ?? "{}").utf8)
    }

    func stop() throws {
        if refusesToStop { throw DesktopError.timeout("the desktop's VM did not stop") }
        stopped = true
        state = .ended
    }
}

private final class FakeVMBackend: DesktopVMBackend {
    let guestOS: DesktopGuestOS
    let eventCapacity: Int
    var created: [FakeVMInstance] = []

    init(guestOS: DesktopGuestOS, eventCapacity: Int = 8) {
        self.guestOS = guestOS
        self.eventCapacity = eventCapacity
    }

    func createVM(spec: DesktopVMSpec) throws -> DesktopVMInstance {
        let vm = FakeVMInstance(spec: spec, eventCapacity: eventCapacity)
        created.append(vm)
        return vm
    }
}

final class DesktopManagerTests: XCTestCase {
    func testLifecycleAndEnvironmentForwarding() throws {
        let backend = FakeVMBackend(guestOS: .macOS)
        let manager = DesktopManager(backend: backend, hostEnvironment: {
            ["LANG": "en_US.UTF-8", "SECRET": "never-forwarded"]
        })

        let created = try manager.create(DesktopCreateRequest(width: 1280, height: 800, scale: 2, timeoutMS: 60_000))
        XCTAssertEqual(created.boundary, "kernel")
        XCTAssertEqual(created.displays.count, 1)
        XCTAssertEqual(created.features.keyboard, "available")

        let described = try manager.describe(DesktopHandleRequest(desktop: created.desktop))
        XCTAssertEqual(described.state, "running")

        let launched = try manager.launch(DesktopLaunchRequest(
            desktop: created.desktop,
            argv: ["/usr/bin/open", "-a", "TextEdit"],
            environment: ["LANG", "UNSET_VAR"],
            timeoutMS: 5_000
        ))
        XCTAssertEqual(launched.pid, 4242)
        let vm = try XCTUnwrap(backend.created.first)
        XCTAssertEqual(vm.launched.count, 1)
        XCTAssertEqual(vm.launched[0].1, ["LANG": "en_US.UTF-8"])

        let winHandle = UUID().uuidString.lowercased()
        vm.fakeWindows = [
            DesktopWindow(
                window: winHandle,
                id: "window:1",
                pid: 4242,
                processStartID: "vm-gen-1",
                bounds: DesktopBounds(x: 10, y: 20, width: 640, height: 480),
                onScreen: true
            ),
        ]
        let listed = try manager.windows(DesktopWindowsRequest(desktop: created.desktop, limit: 16))
        XCTAssertEqual(listed.windows.count, 1)
        XCTAssertEqual(listed.windows[0].window, winHandle)

        // Wait with no events is a success with a cursor.
        let emptyWait = try manager.wait(DesktopWaitRequest(
            desktop: created.desktop, after: "", events: ["window-opened", "damage"], limit: 16, timeoutMS: 500
        ))
        XCTAssertTrue(emptyWait.events.isEmpty)
        XCTAssertEqual(emptyWait.cursor, "c:0")

        // Append events, filter by requested kind, and advance cursor.
        vm.events.append(DesktopEvent(kind: "window-opened", window: winHandle,
                                      bounds: DesktopBounds(x: 10, y: 20, width: 640, height: 480)))
        vm.events.append(DesktopEvent(kind: "damage", regions: [DesktopBounds(x: 0, y: 0, width: 64, height: 64)]))
        let got = try manager.wait(DesktopWaitRequest(
            desktop: created.desktop, after: emptyWait.cursor, events: ["damage"], limit: 16, timeoutMS: 500
        ))
        XCTAssertEqual(got.events.count, 1)
        XCTAssertEqual(got.events[0].kind, "damage")
        XCTAssertEqual(got.cursor, "c:2")

        // When the VM ends on its own, describe reports ended, launch/windows/wait return unavailable,
        // and destroy releases the handle so subsequent calls return stale.
        vm.state = .ended
        XCTAssertEqual(try manager.describe(DesktopHandleRequest(desktop: created.desktop)).state, "ended")
        XCTAssertThrowsError(try manager.windows(DesktopWindowsRequest(desktop: created.desktop, limit: 1))) { error in
            XCTAssertEqual((error as? DesktopError)?.code, "unavailable")
        }
        _ = try manager.destroy(DesktopHandleRequest(desktop: created.desktop))
        XCTAssertTrue(vm.stopped)
        XCTAssertThrowsError(try manager.describe(DesktopHandleRequest(desktop: created.desktop))) { error in
            XCTAssertEqual((error as? DesktopError)?.code, "stale")
        }
    }

    func testMacOSLicenseLimitAndDestroyFreesSlot() throws {
        let backend = FakeVMBackend(guestOS: .macOS)
        let manager = DesktopManager(backend: backend)
        let req = DesktopCreateRequest(width: 1024, height: 768, scale: 2, timeoutMS: 60_000)

        let first = try manager.create(req)
        let second = try manager.create(req)
        XCTAssertThrowsError(try manager.create(req)) { error in
            XCTAssertEqual((error as? DesktopError)?.code, "limit")
        }

        // Destroying one frees its slot for a new macOS VM.
        _ = try manager.destroy(DesktopHandleRequest(desktop: first.desktop))
        let third = try manager.create(req)
        XCTAssertNotEqual(third.desktop, first.desktop)
        XCTAssertNotEqual(third.desktop, second.desktop)
        manager.destroyAll()
    }

    func testAFailedStopKeepsTheHandleAndTheSlot() throws {
        let backend = FakeVMBackend(guestOS: .linux)
        let manager = DesktopManager(backend: backend, maxLinuxDesktops: 1)
        let request = DesktopCreateRequest(width: 800, height: 600, scale: 1, timeoutMS: 60_000)
        let handle = DesktopHandleRequest(desktop: try manager.create(request).desktop)
        backend.created[0].refusesToStop = true
        assertCode("timeout") { try manager.destroy(handle) }
        assertCode("limit") { try manager.create(request) }
        backend.created[0].refusesToStop = false
        _ = try manager.destroy(handle)
        _ = try manager.create(request)
    }

    func testSessionAndMediaCallsReachTheVMThatIssuedTheHandle() throws {
        let backend = FakeVMBackend(guestOS: .linux)
        let manager = DesktopManager(backend: backend)
        func call(_ contract: String, _ operation: String, _ payload: String) throws -> [String: Any] {
            let answer = try manager.forward(contract: contract, operation: operation, payload: Data(payload.utf8), withinMS: 1_000)
            return try XCTUnwrap(JSONSerialization.jsonObject(with: answer) as? [String: Any])
        }
        let session = DesktopWire.sessionContract, media = DesktopWire.mediaContract
        XCTAssertEqual((try call(session, "discover", #"{"pid":7,"limit":4}"#)["windows"] as? [Any])?.count, 0)
        assertCode("unavailable") { try call(media, "endpoints", "{}") }

        let request = DesktopCreateRequest(width: 800, height: 600, scale: 1, timeoutMS: 60_000)
        let desktops = [try manager.create(request).desktop, try manager.create(request).desktop].sorted()
        let first = try XCTUnwrap(backend.created.first { $0.desktop == desktops[0] })
        let second = try XCTUnwrap(backend.created.first { $0.desktop == desktops[1] })
        let window = UUID().uuidString.lowercased(), other = UUID().uuidString.lowercased(), opened = UUID().uuidString.lowercased()

        // Both have the PID, and the second one also claims the first one's window.
        first.answers["discover"] = #"{"windows":[{"window":"\#(window)"}]}"#
        second.answers["discover"] = #"{"windows":[{"window":"\#(window)"},{"window":"\#(other)"}]}"#
        XCTAssertEqual((try call(session, "discover", #"{"pid":7,"limit":2}"#)["windows"] as? [Any])?.count, 2)
        _ = try call(session, "bind", #"{"window":"\#(window)"}"#)
        _ = try call(session, "capture", #"{"window":"\#(other)"}"#)
        XCTAssertEqual(first.forwarded, ["discover", "bind"])
        XCTAssertEqual(second.forwarded, ["discover", "capture"])

        second.answers["open"] = #"{"session":"\#(opened)"}"#
        _ = try call(media, "open", #"{"endpoint":"\#(second.desktop)"}"#)
        _ = try call(media, "read", #"{"session":"\#(opened)"}"#)
        XCTAssertEqual(second.forwarded.suffix(2), ["open", "read"])

        assertCode("invalid") { try call(session, "bind", #"{"window":"nothing"}"#) }
        assertCode("invalid") { try call(session, "bind", "[]") }
        assertCode("stale") { try call(session, "bind", #"{"window":"\#(UUID().uuidString.lowercased())"}"#) }
        _ = try manager.destroy(DesktopHandleRequest(desktop: second.desktop))
        assertCode("stale") { try call(media, "read", #"{"session":"\#(opened)"}"#) }
    }

    private func assertCode<T>(_ code: String, line: UInt = #line, _ body: () throws -> T) {
        XCTAssertThrowsError(try body(), line: line) { XCTAssertEqual(($0 as? DesktopError)?.code, code, line: line) }
    }

    func testLinuxVMsDoNotShareMacOSTwoVMLimit() throws {
        let backend = FakeVMBackend(guestOS: .linux)
        let manager = DesktopManager(backend: backend, maxLinuxDesktops: 4)
        let req = DesktopCreateRequest(width: 1280, height: 720, scale: 1, timeoutMS: 60_000)

        _ = try manager.create(req)
        _ = try manager.create(req)
        _ = try manager.create(req)
        XCTAssertEqual(backend.created.count, 3)
        manager.destroyAll()
    }

    func testEventLogReportsDroppedWhenCursorFallsBehind() throws {
        let log = DesktopEventLog(capacity: 2)
        for i in 1...4 {
            log.append(DesktopEvent(kind: "damage", regions: [DesktopBounds(x: i, y: 0, width: 10, height: 10)]))
        }
        let resp = try log.read(after: "c:1", kinds: ["damage"], limit: 16)
        XCTAssertEqual(resp.dropped, true)
        XCTAssertEqual(resp.events.count, 2)
        XCTAssertEqual(resp.cursor, "c:4")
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
        let spec = DesktopVMSpec(handle: UUID().uuidString.lowercased(), width: 1280, height: 800,
                                 scale: 1, timeoutMS: 30_000, guestOS: .linux)
        do {
            let config = try backend.makeConfiguration(spec: spec, diskURL: disk)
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
