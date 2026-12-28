// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtSurface",
    platforms: [.macOS(.v12), .iOS(.v13)],
    products: [.library(name: "ExtSurface", targets: ["ExtSurface"])],
    targets: [
        .target(name: "ExtSurface"),
        .testTarget(name: "ExtSurfaceTests", dependencies: ["ExtSurface"]),
    ],
    swiftLanguageVersions: [.v5]
)
