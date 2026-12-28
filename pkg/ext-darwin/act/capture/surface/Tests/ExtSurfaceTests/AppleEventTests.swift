#if os(macOS)
import AppKit
import XCTest
@testable import ExtSurface

final class AppleEventTests: XCTestCase {
    func testNativeErrorsKeepTheirCategory() {
        for (status, expected) in [(-1743, SystemAppleEventError.denied), (-1712, .timeout),
            (-600, .targetUnavailable), (-609, .targetUnavailable), (-1708, .unsupportedReply), (-1, .nativeFailure)] {
            XCTAssertEqual(SystemAppleEvent.nativeError(status), expected)
        }
    }

    func testRepliesAreBoundedAndNeverCoerceObjectsToText() throws {
        XCTAssertEqual(try SystemAppleEvent.decode(NSAppleEventDescriptor(string: "ok"), maxBytes: 64), .string("ok"))
        XCTAssertEqual(try SystemAppleEvent.decode(NSAppleEventDescriptor(int32: 17), maxBytes: 4), .integer(17))
        XCTAssertEqual(try SystemAppleEvent.decode(nil, maxBytes: 64), .none)
        XCTAssertThrowsError(try SystemAppleEvent.decode(NSAppleEventDescriptor(string: "oversize"), maxBytes: 1)) {
            XCTAssertEqual($0 as? SystemAppleEventError, .tooLarge)
        }
        XCTAssertThrowsError(try SystemAppleEvent.decode(NSAppleEventDescriptor.list(), maxBytes: 1024)) {
            XCTAssertEqual($0 as? SystemAppleEventError, .unsupportedReply)
        }
        XCTAssertThrowsError(try SystemAppleEvent.decode(NSAppleEventDescriptor(double: .infinity), maxBytes: 8)) {
            XCTAssertEqual($0 as? SystemAppleEventError, .unsupportedReply)
        }
    }
}
#endif
