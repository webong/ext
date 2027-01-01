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
        // Core engine (lib/pledge, lib/ledger)
        .library(name: "ExtGuest", targets: ["ExtGuest"]),
        // Export the four ext_pledge_guest_* C symbols so any ext-go/cengine/cguest/backend host can
        // load the guest. Needs one ext_pledge_guest_factory definition.
        .library(name: "ExtGuestABI", targets: ["ExtGuestABI"]),
        // macOS only: the engine's host, for a guest at the other end of a socket the app connected.
        .library(name: "ExtHost", targets: ["ExtHost"]),
        // The engine's package store: install, upgrade, replace, remove and load reviewed
        // ext.io/v1 packages under a root the app supplies, and read several roots as one.
        .library(name: "ExtPackageStore", targets: ["ExtPackageStore"]),
        .library(name: "ExtPeer", targets: ["ExtPeer"]),
        // Mobile app-to-app peer transports: Universal Link handoff, App Group ledger/socket,
        // mutual-auth paired loopback sessions, and policy-driven peer selection.
        .library(name: "ExtPeerMobile", targets: ["ExtPeerMobile"]),

        // Wasm addon hosts
        .library(name: "ExtWasmWebView", targets: ["ExtWasmWebView"]),

        // Web / browser (cookies, userscripts, bookmarklets, WKWebView workspace)
        .library(name: "ExtWeb", targets: ["ExtWeb"]),
        .library(name: "ExtWebKit", targets: ["ExtWebKit"]),
        .library(name: "ExtWebWorkspacePeer", targets: ["ExtWebWorkspacePeer"]),

        // OS mechanisms & capability peers
        .library(name: "ExtHostResources", targets: ["ExtHostResources"]),
        .library(name: "ExtUserDesktop", targets: ["ExtUserDesktop"]),
        .library(name: "ExtSurface", targets: ["ExtSurface"]),
        .library(name: "ExtClipboard", targets: ["ExtClipboard"]),
        .library(name: "ExtShare", targets: ["ExtShare"]),
        .library(name: "ExtPrivilege", targets: ["ExtPrivilege"]),
        // macOS only: a program in a pseudo-terminal, which the engine starts and can confine.
        .library(name: "ExtTerminal", targets: ["ExtTerminal"]),
        .library(name: "ExtAudio", targets: ["ExtAudio"]),
        .library(name: "ExtAudioPeer", targets: ["ExtAudioPeer"]),
        .library(name: "ExtMediaPeer", targets: ["ExtMediaPeer"]),
        .library(name: "ExtAppleEventPeer", targets: ["ExtAppleEventPeer"]),
        .library(name: "ExtPointerPeer", targets: ["ExtPointerPeer"]),
        .library(name: "ExtML", targets: ["ExtML"]),
        .library(name: "ExtNetwork", targets: ["ExtNetwork"]),

        // Conformance fixtures
        .library(name: "ExtConformanceFixture", type: .dynamic, targets: ["ExtConformanceFixture"]),
        .executable(name: "ExtFramesGuest", targets: ["ExtFramesGuest"]),
    ],
    targets: [
        .binaryTarget(name: "CExtPledge", path: "Frameworks/CExtPledge.xcframework"),
        .binaryTarget(name: "CExtLedger", path: "Frameworks/CExtLedger.xcframework"),
        .target(name: "ExtGuest", dependencies: ["CExtPledge"]),
        .target(name: "CExtGuestShim", dependencies: ["CExtPledge"]),
        .target(name: "ExtGuestABI", dependencies: ["ExtGuest", "CExtGuestShim", "CExtPledge"]),
        .target(name: "ExtHost", dependencies: ["CExtPledge"]),
        .testTarget(name: "ExtHostTests", dependencies: ["ExtHost", "ExtGuest"]),
        .target(name: "ExtConformanceFixture", dependencies: ["ExtGuest", "ExtGuestABI"]),
        .executableTarget(name: "ExtFramesGuest", dependencies: ["ExtGuest"]),
        .target(name: "ExtPackageStore", dependencies: ["CExtPledge"]),
        .target(name: "ExtPeer", dependencies: ["CExtPledge", "CExtLedger", "ExtGuest"], linkerSettings: [
            .linkedFramework("CoreFoundation"),
            .linkedFramework("ApplicationServices", .when(platforms: [.macOS])),
            .linkedFramework("UIKit", .when(platforms: [.iOS])),
        ]),
        .testTarget(name: "ExtPeerTests", dependencies: ["ExtPeer", "ExtGuest"]),
        .testTarget(name: "ExtPackageStoreTests", dependencies: ["ExtPackageStore", "CExtPledge"]),
        .target(name: "ExtPeerMobile", dependencies: ["CExtPledge", "CExtLedger", "ExtGuest", "ExtPeer"]),
        .testTarget(name: "ExtPeerMobileTests", dependencies: ["ExtPeerMobile", "ExtGuest", "ExtPeer"]),
        .target(name: "ExtWasmWebView"),
        .testTarget(name: "ExtWasmWebViewTests", dependencies: ["ExtWasmWebView"]),
        .target(name: "ExtWeb"),
        .target(name: "ExtWebKit", dependencies: ["ExtWeb"]),
        .target(name: "ExtWebWorkspacePeer", dependencies: ["ExtGuest", "ExtPeer", "ExtWeb", "ExtWebKit"]),
        .testTarget(name: "ExtWebWorkspacePeerTests", dependencies: ["ExtGuest", "ExtPeer", "ExtWeb", "ExtWebWorkspacePeer"]),
        .target(name: "ExtClipboard"),
        .target(name: "ExtSurface"),
        .target(name: "ExtAppleEventPeer", dependencies: ["ExtSurface", "ExtGuest", "ExtPeer"]),
        .testTarget(name: "ExtAppleEventPeerTests", dependencies: ["ExtAppleEventPeer", "ExtSurface", "ExtGuest"]),
        .target(name: "ExtPointerPeer", dependencies: ["ExtSurface", "ExtGuest", "ExtPeer"]),
        .testTarget(name: "ExtPointerPeerTests", dependencies: ["ExtPointerPeer", "ExtSurface", "ExtGuest"]),
        .target(name: "ExtHostResources", dependencies: ["CExtLedger"], linkerSettings: [
            .linkedFramework("CoreFoundation"),
            .linkedFramework("ApplicationServices", .when(platforms: [.macOS])),
            .linkedFramework("UIKit", .when(platforms: [.iOS])),
        ]),
        .testTarget(name: "ExtHostResourcesTests", dependencies: ["ExtHostResources"]),
        .target(name: "ExtUserDesktop", dependencies: ["CExtPledge", "CExtLedger", "ExtSurface"]),
        .testTarget(name: "ExtUserDesktopTests", dependencies: ["ExtUserDesktop", "ExtSurface"]),
        .target(name: "ExtShare"),
        .target(name: "ExtPrivilege", linkerSettings: [
            .linkedFramework("Security", .when(platforms: [.macOS])),
        ]),
        .target(name: "ExtTerminal", dependencies: ["CExtPledge"]),
        .target(name: "ExtAudio"),
        .target(name: "ExtAudioPeer", dependencies: ["ExtAudio", "ExtSurface", "ExtGuest", "ExtPeer"]),
        .target(name: "ExtMediaPeer", dependencies: ["ExtAudio", "ExtAudioPeer", "ExtSurface", "ExtGuest", "ExtPeer"]),
        .testTarget(name: "ExtMediaPeerTests", dependencies: ["ExtMediaPeer", "ExtSurface", "ExtGuest", "ExtPeer"]),
        .testTarget(name: "ExtAudioPeerTests", dependencies: ["ExtAudioPeer", "ExtGuest", "ExtPeer"]),
        .target(name: "ExtML"),
        .target(name: "ExtNetwork"),
        .testTarget(name: "ExtGuestTests", dependencies: ["ExtGuest", "ExtGuestABI", "CExtPledge"]),
    ],
    swiftLanguageVersions: [.v5]
)

if withWamr {
    package.products.append(.library(name: "ExtWasmWamr", targets: ["ExtWasmWamr"]))
    package.targets.append(contentsOf: [
        .binaryTarget(name: "CExtWamr", path: "Frameworks/CExtWamr.xcframework"),
        // CExtPledge supplies the engine core that CExtWamr's host objects use.
        .target(name: "ExtWasmWamr", dependencies: ["CExtWamr", "CExtPledge"]),
        .testTarget(name: "ExtWasmWamrTests", dependencies: ["ExtWasmWamr"]),
    ])
}
