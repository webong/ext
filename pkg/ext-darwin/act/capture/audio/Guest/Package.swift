// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtAudioGuest",
    platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../../..")],
    targets: [
        .executableTarget(name: "ExtAudioGuest", dependencies: [
            .product(name: "ExtAudioPeer", package: "ext-darwin"),
            .product(name: "ExtPluginGuest", package: "ext-darwin"),
        ]),
    ]
)
