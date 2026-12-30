// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtSurfaceGuest",
    platforms: [.macOS(.v12)],
    dependencies: [.package(path: "../../../..")],
    targets: [
        .executableTarget(name: "ExtSurfaceGuest", dependencies: [
            .product(name: "ExtGuest", package: "ext-darwin"),
            .product(name: "ExtSurface", package: "ext-darwin"),
            .product(name: "ExtHostResources", package: "ext-darwin"),
            .product(name: "ExtUserDesktop", package: "ext-darwin"),
        ]),
    ]
)
