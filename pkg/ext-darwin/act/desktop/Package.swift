// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtDesktop",
    platforms: [.macOS(.v13)],
    products: [.library(name: "ExtDesktop", targets: ["ExtDesktop"])],
    dependencies: [.package(path: "../..")],
    targets: [
        .target(name: "ExtDesktop", dependencies: [.product(name: "ExtHost", package: "ext-darwin")]),
        .testTarget(name: "ExtDesktopTests", dependencies: ["ExtDesktop"]),
    ],
    swiftLanguageVersions: [.v5]
)
