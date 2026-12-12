// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "PeerWebViewFixture",
    platforms: [.macOS(.v12)],
    dependencies: [.package(name: "Ext", path: "../../../../pkg/ext-darwin")],
    targets: [
        .executableTarget(
            name: "PeerWebViewFixture",
            dependencies: [
                .product(name: "ExtPluginGuest", package: "Ext"),
                .product(name: "ExtPluginPeer", package: "Ext"),
                .product(name: "ExtWebViewPeer", package: "Ext"),
            ]
        ),
    ]
)
