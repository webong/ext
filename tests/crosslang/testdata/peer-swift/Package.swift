// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "PeerDriver",
    platforms: [.macOS(.v12)],
    dependencies: [.package(name: "Ext", path: "../../../../pkg/ext-darwin")],
    targets: [
        .executableTarget(
            name: "PeerDriver",
            dependencies: [.product(name: "ExtPeer", package: "Ext")]
        ),
        .executableTarget(
            name: "MobilePeerDriver",
            dependencies: [
                .product(name: "ExtGuest", package: "Ext"),
                .product(name: "ExtPeer", package: "Ext"),
                .product(name: "ExtPeerMobile", package: "Ext"),
            ]
        ),
    ]
)
