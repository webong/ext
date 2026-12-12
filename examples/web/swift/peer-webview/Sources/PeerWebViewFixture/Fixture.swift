import AppKit
import ExtPluginGuest
import ExtPluginPeer
import ExtWebViewPeer
import Foundation
@preconcurrency import WebKit

@MainActor
private final class Navigation: NSObject, WKNavigationDelegate {
    var onStart: () -> Void = {}
    private var loading: CheckedContinuation<Void, Error>?

    func load(_ view: WKWebView, initialValue: Int) async throws {
        try await withCheckedThrowingContinuation { continuation in
            loading = continuation
            view.loadHTMLString(
                "<!doctype html><title>Ext peer fixture</title><output id='value'>\(initialValue)</output>",
                baseURL: URL(string: "https://webview-fixture.invalid/")!
            )
        }
    }

    func webView(_ webView: WKWebView, didStartProvisionalNavigation navigation: WKNavigation!) {
        onStart()
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        finish(nil)
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) {
        finish(error)
    }

    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        finish(error)
    }

    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
        onStart()
        finish(FixtureError.rendererTerminated)
    }

    private func finish(_ error: Error?) {
        let pending = loading
        loading = nil
        if let error { pending?.resume(throwing: error) }
        else { pending?.resume() }
    }
}

private enum FixtureError: Error {
    case usage, rendererTerminated, badResult, unknownCommand
}

@MainActor
private final class OwnerApproval {
    var armed = false

    func approve(_ request: WebViewApproval) -> Bool {
        guard armed, request.target == "selected", request.scriptId == "increment" else { return false }
        armed = false
        return true
    }
}

@main
struct PeerWebViewFixture {
    @MainActor static func main() async throws {
        guard CommandLine.arguments.count == 2 else { throw FixtureError.usage }
        NSApplication.shared.setActivationPolicy(.prohibited)

        let owner = OwnerApproval()
        let views = try AppWebViewHost { request in owner.approve(request) }
        let selectedNavigation = Navigation()
        let controlNavigation = Navigation()
        var selected = WKWebView()
        let control = WKWebView()
        selected.navigationDelegate = selectedNavigation
        control.navigationDelegate = controlNavigation
        try await selectedNavigation.load(selected, initialValue: 0)
        try await controlNavigation.load(control, initialValue: 100)

        let scripts = ["increment": """
            const value = document.querySelector('#value');
            const next = Number(value.textContent) + 1;
            value.textContent = String(next);
            return next;
            """]
        try views.register(selected, target: "selected", scripts: scripts)
        selectedNavigation.onStart = { views.invalidateNavigation(target: "selected") }

        let host = try PeerHost(ledgerPath: CommandLine.arguments[1])
        let service = try views.makeService(
            identity: Identity(id: "example/registered-webview", revision: "fixture-1"),
            authorize: { _ in
                // The transport establishes the same OS user. The owner gates
                // every script request through OwnerApproval.
            }
        )
        let publication = try host.publish(service)
        defer { try? publication.withdraw() }

        let goIdentity = Identity(id: "example/embedded-go", revision: "fixture-1")
        let goContract = ContractRef(name: "example.embedded", version: "v1")
        let goDescriptor = Descriptor(
            identity: goIdentity, contracts: [Contract(name: goContract.name, version: goContract.version,
            operations: [Operation(name: "status")])]
        )
        let peer = try await host.connect(
            identity: goIdentity, contract: goContract, operations: ["status"], expectedDescriptor: goDescriptor
        )
        let rawStatus = try await peer.call("status")
        peer.close()
        guard let goStatus = try JSONSerialization.jsonObject(with: rawStatus) as? [String: String],
            goStatus == ["owner": "go"]
        else { throw FixtureError.badResult }
        try report(["ready": true, "goOwner": "go"])

        while let command = await Task.detached(operation: { readLine() }).value {
            switch command {
            case "approve-once":
                owner.armed = true
            case "inspect":
                let selectedValue = try await selected.evaluateJavaScript("document.querySelector('#value').textContent")
                let controlValue = try await control.evaluateJavaScript("document.querySelector('#value').textContent")
                guard let selectedValue = selectedValue as? String, let controlValue = controlValue as? String else {
                    throw FixtureError.badResult
                }
                try report(["selected": selectedValue, "control": controlValue])
                continue
            case "navigate":
                try await selectedNavigation.load(selected, initialValue: 0)
            case "replace":
                // Keep the original navigation delegate installed until its
                // view is replaced. A separate delegate initializes the new view.
                let replacement = WKWebView()
                let loading = Navigation()
                replacement.navigationDelegate = loading
                try await loading.load(replacement, initialValue: 10)
                selected.navigationDelegate = nil
                selected = replacement
                selected.navigationDelegate = selectedNavigation
                try views.register(selected, target: "selected", scripts: scripts)
            case "unregister":
                views.unregister(target: "selected")
            case "quit":
                try publication.withdraw()
                try report(["command": command])
                return
            default:
                throw FixtureError.unknownCommand
            }
            try report(["command": command])
        }
    }

    private static func report(_ value: [String: Any]) throws {
        let data = try JSONSerialization.data(withJSONObject: value, options: [.sortedKeys])
        try FileHandle.standardOutput.write(contentsOf: data + Data([0x0A]))
    }
}
