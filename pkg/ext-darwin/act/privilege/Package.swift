// swift-tools-version:5.10
import PackageDescription

let package = Package(
    name: "ExtPrivilege",
    platforms: [.macOS(.v12), .iOS(.v13)],
    products: [.library(name: "ExtPrivilege", targets: ["ExtPrivilege"])],
    targets: [
        .target(name: "ExtPrivilege", linkerSettings: [
            .linkedFramework("Security", .when(platforms: [.macOS])),
        ]),
        .testTarget(name: "ExtPrivilegeTests", dependencies: ["ExtPrivilege"]),
    ],
    swiftLanguageVersions: [.v5]
)
