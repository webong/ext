import PublishedCheck
import XCTest

final class PublishedCheckTests: XCTestCase {
    @MainActor
    func testAttachedWebViewFromThePublishedPackage() throws {
        let profiles = try PublishedCheck.run()
        print("PASS attached WebKit profiles: \(profiles.sorted().joined(separator: ", "))")
    }
}
