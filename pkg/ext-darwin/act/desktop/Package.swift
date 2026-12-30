// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtDesktop",
    platforms: [.macOS(.v13)],
    products: [.library(name: "ExtDesktop", targets: ["ExtDesktop"])],
    dependencies: [.package(path: "../..")],
    targets: [
        // lib/surface, built from source with its parser private to it.
        .target(name: "CExtSurface", cSettings: [.define("EXT_SURFACE_STATIC"), .headerSearchPath("private")]),
        .target(name: "ExtDesktop", dependencies: ["CExtSurface", .product(name: "ExtHost", package: "ext-darwin")]),
        .testTarget(name: "ExtDesktopTests", dependencies: ["ExtDesktop"]),
    ],
    swiftLanguageVersions: [.v5]
)
