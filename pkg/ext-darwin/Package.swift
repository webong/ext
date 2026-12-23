// swift-tools-version:5.10
import Foundation
import PackageDescription

// The WAMR host is opt-in: it is part of the package only once scripts/ext-darwin-wamr-xcframework.sh
// has built Frameworks/CExtWamr.xcframework, so a build that does not want WAMR never needs it.
let wamrFramework = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
    .appendingPathComponent("Frameworks/CExtWamr.xcframework").path
let withWamr = FileManager.default.fileExists(atPath: wamrFramework)

// Development manifest. It builds against the xcframework produced by
// scripts/ext-darwin-xcframework.sh; a release manifest points the binary
// target at a published archive with a checksum instead.
let package = Package(
    name: "Ext",
    platforms: [.macOS(.v12), .iOS(.v13)],
    products: [
        // Author a plugin: Guest, Descriptor, Call, RemoteError.
        .library(name: "ExtPluginGuest", targets: ["ExtPluginGuest"]),
        // Export the four ext_pledge_guest_* C symbols so any ext-go/cengine/cguest/backend host can
        // load the plugin. Needs one ext_pledge_guest_factory definition.
        .library(name: "ExtPluginExports", targets: ["ExtPluginExports"]),
        // The engine's package store: install, upgrade, replace, remove and load reviewed
        // ext.io/v1 packages under a root the app supplies, and read several roots as one.
        // Host side, but it spawns nothing, so it ships in CExtEngine.
        .library(name: "ExtPluginStore", targets: ["ExtPluginStore"]),
        .library(name: "ExtPluginPeer", targets: ["ExtPluginPeer"]),
        // Host a WebAssembly reactor in a hidden web view (docs/plugin-reactor-abi.md).
        .library(name: "ExtPluginWebView", targets: ["ExtPluginWebView"]),
        // Test fixture for the cross-language conformance suite.
        .library(name: "ExtConformancePlugin", type: .dynamic, targets: ["ExtConformancePlugin"]),
        // The frames conformance guest: a JSON-line process the Go cross-language suite drives.
        .executable(name: "ExtFramesGuest", targets: ["ExtFramesGuest"]),
        // The portable web rules of src/ctx/web: cookies, userscripts and bookmarklets. It has no
        // dependency on the plugin code or the engine. Sources/ExtWeb is a link to pkg/ext-darwin/web,
        // where the code and its tests live.
        .library(name: "ExtWeb", targets: ["ExtWeb"]),
        .library(name: "ExtWebKit", targets: ["ExtWebKit"]),
        .library(name: "ExtWebViewPeer", targets: ["ExtWebViewPeer"]),
        .library(name: "ExtClipboard", targets: ["ExtClipboard"]),
        .library(name: "ExtSystem", targets: ["ExtSystem"]),
        .library(name: "ExtAppleEventPeer", targets: ["ExtAppleEventPeer"]),
        .library(name: "ExtPointerPeer", targets: ["ExtPointerPeer"]),
        .library(name: "ExtHost", targets: ["ExtHost"]),
        .library(name: "ExtShare", targets: ["ExtShare"]),
        .library(name: "ExtPrivilege", targets: ["ExtPrivilege"]),
        .library(name: "ExtAudio", targets: ["ExtAudio"]),
        .library(name: "ExtAudioPeer", targets: ["ExtAudioPeer"]),
        .library(name: "ExtMediaPeer", targets: ["ExtMediaPeer"]),
        .library(name: "ExtML", targets: ["ExtML"]),
        .library(name: "ExtNetwork", targets: ["ExtNetwork"]),
    ],
    targets: [
        .binaryTarget(name: "CExtEngine", path: "Frameworks/CExtEngine.xcframework"),
        .binaryTarget(name: "CExtLedger", path: "Frameworks/CExtLedger.xcframework"),
        .target(name: "ExtPluginGuest", dependencies: ["CExtEngine"]),
        .target(name: "CExtPluginShim", dependencies: ["CExtEngine"]),
        .target(name: "ExtPluginExports", dependencies: ["ExtPluginGuest", "CExtPluginShim", "CExtEngine"]),
        .target(name: "ExtConformancePlugin", dependencies: ["ExtPluginGuest", "ExtPluginExports"]),
        .executableTarget(name: "ExtFramesGuest", dependencies: ["ExtPluginGuest"]),
        .target(name: "ExtPluginStore", dependencies: ["CExtEngine"]),
        .target(name: "ExtPluginPeer", dependencies: ["CExtEngine", "CExtLedger", "ExtPluginGuest"], linkerSettings: [
            .linkedFramework("CoreFoundation"),
            .linkedFramework("ApplicationServices", .when(platforms: [.macOS])),
            .linkedFramework("UIKit", .when(platforms: [.iOS])),
        ]),
        .testTarget(name: "ExtPluginPeerTests", dependencies: ["ExtPluginPeer", "ExtPluginGuest"]),
        .testTarget(name: "ExtPluginStoreTests", dependencies: ["ExtPluginStore", "CExtEngine"]),
        .target(name: "ExtPluginWebView"),
        .testTarget(name: "ExtPluginWebViewTests", dependencies: ["ExtPluginWebView"]),
        .target(name: "ExtWeb"),
        .target(name: "ExtWebKit", dependencies: ["ExtWeb"]),
        .target(name: "ExtWebViewPeer", dependencies: ["ExtPluginGuest", "ExtPluginPeer", "ExtWeb", "ExtWebKit"]),
        .testTarget(name: "ExtWebViewPeerTests", dependencies: ["ExtPluginGuest", "ExtPluginPeer", "ExtWeb", "ExtWebViewPeer"]),
        .target(name: "ExtClipboard"),
        .target(name: "ExtSystem"),
        .target(name: "ExtAppleEventPeer", dependencies: ["ExtSystem", "ExtPluginGuest", "ExtPluginPeer"]),
        .testTarget(name: "ExtAppleEventPeerTests", dependencies: ["ExtAppleEventPeer", "ExtSystem", "ExtPluginGuest"]),
        .target(name: "ExtPointerPeer", dependencies: ["ExtSystem", "ExtPluginGuest", "ExtPluginPeer"]),
        .testTarget(name: "ExtPointerPeerTests", dependencies: ["ExtPointerPeer", "ExtSystem", "ExtPluginGuest"]),
        .target(name: "ExtHost", dependencies: ["CExtLedger"], linkerSettings: [
            .linkedFramework("CoreFoundation"),
            .linkedFramework("ApplicationServices", .when(platforms: [.macOS])),
            .linkedFramework("UIKit", .when(platforms: [.iOS])),
        ]),
        .testTarget(name: "ExtHostTests", dependencies: ["ExtHost"]),
        .target(name: "ExtShare"),
        .target(name: "ExtPrivilege", linkerSettings: [
            .linkedFramework("Security", .when(platforms: [.macOS])),
        ]),
        .target(name: "ExtAudio"),
        .target(name: "ExtAudioPeer", dependencies: ["ExtAudio", "ExtSystem", "ExtPluginGuest", "ExtPluginPeer"]),
        .target(name: "ExtMediaPeer", dependencies: ["ExtAudio", "ExtAudioPeer", "ExtSystem", "ExtPluginGuest", "ExtPluginPeer"]),
        .testTarget(name: "ExtMediaPeerTests", dependencies: ["ExtMediaPeer", "ExtSystem", "ExtPluginGuest", "ExtPluginPeer"]),
        .testTarget(name: "ExtAudioPeerTests", dependencies: ["ExtAudioPeer", "ExtPluginGuest", "ExtPluginPeer"]),
        .target(name: "ExtML"),
        .target(name: "ExtNetwork"),
        .testTarget(name: "ExtPluginGuestTests", dependencies: ["ExtPluginGuest", "ExtPluginExports", "CExtEngine"]),
    ],
    swiftLanguageVersions: [.v5]
)

if withWamr {
    package.products.append(.library(name: "ExtPluginWamr", targets: ["ExtPluginWamr"]))
    package.targets.append(contentsOf: [
        .binaryTarget(name: "CExtWamr", path: "Frameworks/CExtWamr.xcframework"),
        // CExtEngine supplies the engine core that CExtWamr's host objects use.
        .target(name: "ExtPluginWamr", dependencies: ["CExtWamr", "CExtEngine"]),
        .testTarget(name: "ExtPluginWamrTests", dependencies: ["ExtPluginWamr"]),
    ])
}
