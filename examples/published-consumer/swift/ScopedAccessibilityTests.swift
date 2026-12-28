import ExtSurface
import XCTest

final class ScopedAccessibilityTests: XCTestCase {
    @MainActor
    func testRejectsAnInvalidExplicitScope() async throws {
        let observer = SystemAccessibilityObserver(options: try AccessibilityOptions(maxElements: 8, maxDepth: 2))
        let scope = AccessibilityScope(pid: 0, processStartID: "invalid")
        let observe: (AccessibilityScope) throws -> ScopedAccessibilityObservation = observer.observe(scope:)
        _ = AccessibilityScope.application(pid:)
        _ = ScopedAccessibilityObservation.read(element:attribute:)
        _ = ScopedAccessibilityObservation.set(element:attribute:value:)
        _ = ScopedAccessibilityObservation.perform(element:action:)
        XCTAssertThrowsError(try observe(scope)) { error in
            XCTAssertEqual(error as? AccessibilityControlError, .invalidInput)
        }
    }
}
