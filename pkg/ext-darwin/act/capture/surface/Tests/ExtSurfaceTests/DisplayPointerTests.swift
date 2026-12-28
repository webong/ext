#if os(macOS)
import CoreGraphics
import XCTest
@testable import ExtSurface

private final class DisplayEvents: DisplayPointerEvents, @unchecked Sendable {
    let selected = PointerDisplay(id: "selected", x: -100, y: 50, width: 100, height: 50)
    let control = PointerDisplay(id: "control", x: 0, y: 0, width: 200, height: 200)
    private let lock = NSLock()
    private var changed = false
    private var allowed = true
    private var failRelease = false
    private var pressed: Set<DesktopPointerButton> = []
    private var recorded: [DesktopPointerEvent] = []
    var events: [DesktopPointerEvent] { lock.lock(); defer { lock.unlock() }; return recorded }
    func replace() { lock.lock(); changed = true; lock.unlock() }
    func deny() { lock.lock(); allowed = false; lock.unlock() }
    func denyRelease() { lock.lock(); failRelease = true; lock.unlock() }
    func inputAllowed() -> Bool { lock.lock(); defer { lock.unlock() }; return allowed }
    func buttonsPressed() -> Bool { lock.lock(); defer { lock.unlock() }; return !pressed.isEmpty }
    func displays() throws -> [PointerDisplay] {
        lock.lock(); defer { lock.unlock() }
        return [changed ? .init(id: "selected", x: -90, y: 50, width: 100, height: 50) : selected, control]
    }
    func displayBounds() throws -> CGRect { CGRect(x: -100, y: 0, width: 300, height: 200) }
    func post(_ event: DesktopPointerEvent) throws {
        lock.lock(); defer { lock.unlock() }
        switch event {
        case .down(let button, _, _): pressed.insert(button)
        case .up(let button, _, _):
            if failRelease { throw DesktopPointerError.nativeFailure }
            pressed.remove(button)
        default: break
        }
        recorded.append(event)
    }
}

final class DisplayPointerTests: XCTestCase {
    func testExactDisplayAndOneInputOwner() throws {
        let native = DisplayEvents()
        let pointer = SystemDisplayPointer(events: native)
        let session = try pointer.openSession(display: native.selected, maxDuration: 30)
        defer { try? session.close() }
        XCTAssertThrowsError(try pointer.openSession(display: native.control, maxDuration: 30)) {
            XCTAssertEqual($0 as? DesktopPointerError, .inputBusy)
        }
        XCTAssertThrowsError(try SystemDesktopPointer(events: native).openSession())
        XCTAssertThrowsError(try SystemDesktopPointer(events: native).click(at: .init(x: 120, y: 0)))
        try session.down(at: .init(x: 1, y: 2))
        try session.move(to: .init(x: 20, y: 30))
        try session.close()
        XCTAssertEqual(native.events, [.down(button: .left, x: -99, y: 52),
            .heldMove(button: .left, x: -80, y: 80), .up(button: .left, x: -80, y: 80)])
        XCTAssertThrowsError(try session.move(to: .init(x: 0, y: 0)))
    }
    func testBoundsAndScrollUseSharedCases() throws {
        var root = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
        while !FileManager.default.fileExists(atPath: root.appendingPathComponent("go.work").path), root.path != "/" { root.deleteLastPathComponent() }
        struct Fixtures: Decodable {
            struct Point: Decodable { let name: String; let x, y: Int; let valid: Bool }
            struct Scroll: Decodable { let value: Int; let valid: Bool }
            let points: [Point]; let scroll: [Scroll]
        }
        let fixtures = try JSONDecoder().decode(Fixtures.self, from: Data(contentsOf: root.appendingPathComponent("tests/fixtures/system/pointer/v1/cases.json")))
        for test in fixtures.points {
            let native = DisplayEvents()
            let session = try SystemDisplayPointer(events: native).openSession(display: native.selected, maxDuration: 30)
            let result = Result { try session.move(to: .init(x: test.x, y: test.y)) }
            XCTAssertEqual((try? result.get()) != nil, test.valid, test.name)
            try session.close()
        }
        for test in fixtures.scroll {
            let native = DisplayEvents()
            let session = try SystemDisplayPointer(events: native).openSession(display: native.selected, maxDuration: 30)
            let result = Result { try session.scroll(at: .init(x: 1, y: 2), deltaY: test.value) }
            XCTAssertEqual((try? result.get()) != nil, test.valid)
            try session.close()
        }
    }
    func testDenialExpiryAndDisplayChangeReleaseHeldInput() async throws {
        let denied = DisplayEvents(); denied.deny()
        XCTAssertThrowsError(try SystemDisplayPointer(events: denied).openSession(display: denied.selected, maxDuration: 30)) {
            XCTAssertEqual($0 as? DesktopPointerError, .permissionDenied)
        }
        XCTAssertTrue(denied.events.isEmpty)
        for changeDisplay in [false, true] {
            let native = DisplayEvents()
            let session = try SystemDisplayPointer(events: native).openSession(display: native.selected, maxDuration: changeDisplay ? 30 : 0.05)
            try session.down(at: .init(x: 1, y: 2))
            if changeDisplay { native.replace() }
            for _ in 0..<200 {
                if session.isClosed { break }
                try await Task.sleep(nanoseconds: 10_000_000)
            }
            XCTAssertTrue(session.isClosed)
            XCTAssertEqual(native.events.last, .up(button: .left, x: -99, y: 52))
            XCTAssertFalse(native.buttonsPressed())
        }
    }
    func testTaskCancellationReleasesAnIdleHeldButton() async throws {
        let native = DisplayEvents()
        let task = Task {
            try await SystemDisplayPointer(events: native).withSession(display: native.selected, maxDuration: 30) { session in
                try session.down(at: .init(x: 1, y: 2))
                try await Task.sleep(nanoseconds: 30_000_000_000)
            }
        }
        for _ in 0..<100 {
            if native.buttonsPressed() { break }
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        XCTAssertTrue(native.buttonsPressed())
        task.cancel()
        do { try await task.value; XCTFail("canceled task completed") } catch is CancellationError {}
        XCTAssertFalse(native.buttonsPressed())
        XCTAssertEqual(native.events.last, .up(button: .left, x: -99, y: 52))
    }
    func testCleanupFailureIsReportedAfterTheSessionStops() throws {
        let native = DisplayEvents()
        let session = try SystemDisplayPointer(events: native).openSession(display: native.selected, maxDuration: 30)
        try session.down(at: .init(x: 1, y: 2)); native.denyRelease()
        XCTAssertThrowsError(try session.close())
        XCTAssertTrue(session.isClosed)
        XCTAssertNotNil(session.cleanupError)
        XCTAssertThrowsError(try session.close())
    }
}
#endif
