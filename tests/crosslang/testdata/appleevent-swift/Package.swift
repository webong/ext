// swift-tools-version:5.10
import PackageDescription
let package = Package(name: "AppleEventFixture", platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../../../pkg/ext-darwin")],
    targets: [.executableTarget(name: "AppleEventFixture", dependencies: [
        .product(name: "ExtAppleEventPeer", package: "ext-darwin"),
        .product(name: "ExtPeer", package: "ext-darwin"),
        .product(name: "ExtGuest", package: "ext-darwin"),
        .product(name: "ExtSurface", package: "ext-darwin"),
    ])])
