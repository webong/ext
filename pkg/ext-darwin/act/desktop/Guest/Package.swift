// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtDesktopGuest",
    platforms: [.macOS(.v13)],
    dependencies: [
        .package(path: ".."),
        .package(path: "../../.."),
    ],
    targets: [
        .executableTarget(
            name: "ExtDesktopGuest",
            dependencies: [
                .product(name: "ExtDesktop", package: "desktop"),
                .product(name: "ExtGuest", package: "ext-darwin"),
            ]
        ),
    ],
    swiftLanguageVersions: [.v5]
)
