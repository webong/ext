// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtClipboardGuest",
    platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../..")],
    targets: [
        .executableTarget(name: "ExtClipboardGuest", dependencies: [
            .product(name: "ExtPluginGuest", package: "ext-darwin"),
            .product(name: "ExtClipboard", package: "ext-darwin"),
        ]),
    ]
)
