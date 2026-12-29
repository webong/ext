// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtDesktop",
    platforms: [.macOS(.v13)],
    products: [.library(name: "ExtDesktop", targets: ["ExtDesktop"])],
    targets: [
        .target(name: "ExtDesktop"),
        .testTarget(name: "ExtDesktopTests", dependencies: ["ExtDesktop"]),
    ],
    swiftLanguageVersions: [.v5]
)
