// swift-tools-version:5.10
import PackageDescription
let package = Package(name: "AppleEventFixture", platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../../../pkg/ext-darwin")],
    targets: [.executableTarget(name: "AppleEventFixture", dependencies: [
        .product(name: "ExtAppleEventPeer", package: "ext-darwin"),
        .product(name: "ExtPluginPeer", package: "ext-darwin"),
        .product(name: "ExtPluginGuest", package: "ext-darwin"),
        .product(name: "ExtSystem", package: "ext-darwin"),
    ])])
