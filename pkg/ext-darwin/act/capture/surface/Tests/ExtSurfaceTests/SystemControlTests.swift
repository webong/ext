import Foundation
import XCTest
@testable import ExtSurface

final class SystemControlTests: XCTestCase {
#if os(macOS)
    func testMediaAndSurfaceBounds() throws {
        XCTAssertThrowsError(try MediaCaptureOptions(framesPerSecond: 0))
        XCTAssertThrowsError(try MediaCaptureOptions(framesPerSecond: 61))
        XCTAssertEqual(try MediaCaptureOptions(systemAudio: true, framesPerSecond: 60).framesPerSecond, 60)
        XCTAssertEqual(try MediaCaptureOptions().maxDuration, 300)
        XCTAssertEqual(try MediaCaptureOptions(maxDuration: 3_600).maxDuration, 3_600)
        for duration in [0, -1, 3_601, .infinity, .nan] as [TimeInterval] {
            XCTAssertThrowsError(try MediaCaptureOptions(maxDuration: duration), "duration \(duration)")
        }

        XCTAssertThrowsError(try SurfaceCaptureOptions(maxPixels: 0))
        XCTAssertEqual(try SurfaceCaptureOptions().timeout, 5)
        for timeout in [0, -1, 3_601, .infinity, .nan] as [TimeInterval] {
            XCTAssertThrowsError(try SurfaceCaptureOptions(timeout: timeout), "capture timeout \(timeout)")
        }
        XCTAssertThrowsError(try SurfaceControlOptions(maxTextLength: 0))
        XCTAssertEqual(try SurfaceControlOptions(maxTextLength: 32).maxTextLength, 32)
        XCTAssertEqual(try SystemAppleEvent.fourCharacterCode("hook"), 0x686f6f6b)
        XCTAssertThrowsError(try SystemAppleEvent.fourCharacterCode("toolong"))
    }

    /// A click names its window and window-local point and keeps its desktop location (issue 277).
    func testWindowedClickCarriesWindowAndLocalPoint() throws {
        let event = try XCTUnwrap(CGEvent(mouseEventSource: nil, mouseType: .leftMouseDown,
                                          mouseCursorPosition: CGPoint(x: 261, y: 470), mouseButton: .left))
        let windowed = try SystemSurfaceController.windowed(event, window: 4242, local: CGPoint(x: 61, y: 77))
        XCTAssertEqual(windowed.getIntegerValueField(SystemSurfaceController.windowNumberField), 4242)
        XCTAssertEqual(windowed.location, CGPoint(x: 261, y: 470))
        XCTAssertEqual(windowed.type, .leftMouseDown)
        let ns = try XCTUnwrap(NSEvent(cgEvent: windowed))
        XCTAssertEqual(ns.windowNumber, 4242)
        let bytes = [UInt8](try XCTUnwrap(windowed.data as Data?))
        let record: [UInt8] = [0x00, 0x02, 0xc0, 0x39, 0x42, 0x74, 0x00, 0x00, 0x42, 0x9a, 0x00, 0x00]
        XCTAssertTrue((0...(bytes.count - record.count)).contains { bytes[$0..<$0 + record.count].elementsEqual(record) },
                      "the window-local point (61, 77) is in the event")
    }

    func testCaptureCarriesBytesInsteadOfRemoteEnvelope() throws {
        let capture = SurfaceCapture(format: "image/png", width: 1, height: 1, data: Data([0]))
        XCTAssertEqual(capture.data, Data([0]))
        let object = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(capture)) as? [String: Any])
        XCTAssertNil(object["base64Data"])
        XCTAssertNil(object["captureId"])
        XCTAssertNil(object["expiresAt"])
    }

    @MainActor
    func testExplicitIsolatedDesktopScopeAndKeyMapping() throws {
        let userController = SystemSurfaceController()
        XCTAssertEqual(userController.controlScope, .userDesktop)
        XCTAssertFalse(userController.keyboardSupported)
        XCTAssertEqual(userController.supportedInputKinds, ["pointer-click", "pointer-drag", "pointer-scroll"])

        let isolated = SystemSurfaceController(scope: .isolatedDesktop)
        XCTAssertEqual(isolated.controlScope, .isolatedDesktop)
        XCTAssertTrue(isolated.keyboardSupported)
        XCTAssertEqual(isolated.supportedInputKinds, [
            "pointer-move", "pointer-click", "pointer-drag",
            "pointer-scroll", "keyboard-text", "keyboard-key",
        ])

        XCTAssertEqual(SystemSurfaceController.virtualKeyCode(for: "enter"), 36)
        XCTAssertEqual(SystemSurfaceController.virtualKeyCode(for: "ESCAPE"), 53)
        XCTAssertNil(SystemSurfaceController.virtualKeyCode(for: "unknown"))
        XCTAssertEqual(SystemSurfaceController.modifierFlags(for: ["command", "SHIFT"]), [.maskCommand, .maskShift])
        XCTAssertNil(SystemSurfaceController.modifierFlags(for: ["meta"]))
    }
#endif
}
