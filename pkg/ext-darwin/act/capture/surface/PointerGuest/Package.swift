// swift-tools-version:5.10
import PackageDescription
let package = Package(name: "ExtPointerGuest", platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../../..")],
    targets: [.executableTarget(name: "ExtPointerGuest", dependencies: [
        .product(name: "ExtPointerPeer", package: "ext-darwin"),
        .product(name: "ExtPluginGuest", package: "ext-darwin"),
        .product(name: "ExtPluginPeer", package: "ext-darwin"),
    ])])
