// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtTerminalGuest",
    platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../..")],
    targets: [
        .executableTarget(
            name: "ExtTerminalGuest",
            dependencies: [
                .product(name: "ExtTerminal", package: "ext-darwin"),
                .product(name: "ExtGuest", package: "ext-darwin"),
            ]
        ),
    ],
    swiftLanguageVersions: [.v5]
)
