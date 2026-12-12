import ExtPluginGuest
import ExtPluginPeer
import ExtWeb
import ExtWebViewPeer
import XCTest
@preconcurrency import WebKit
#if canImport(UIKit)
import UIKit
#endif

@available(iOS 15, *)
@MainActor
final class AppWebViewHostTests: XCTestCase {
    private let identity = Identity(id: "example/app-view", revision: "test")
    private let target = "checkout"
    private let script = "set-marker"
    private let selected = WKWebView(frame: .zero)
    private let control = WKWebView(frame: .zero)
    #if canImport(UIKit)
    private var window: UIWindow?
    #endif

    func testAppTransportRequiresApprovalAndBindsGrantToDocument() async throws {
        var allow = false
        let host = try AppWebViewHost(grantTTLMilliseconds: 1_000) { prompt in
            XCTAssertEqual(prompt.target, self.target)
            XCTAssertEqual(prompt.scriptId, self.script)
            XCTAssertEqual(prompt.documentURL.host, "example.test")
            return allow
        }
        attachViews()
        defer { host.close(); detachViews() }
        try await load(selected)
        try await load(control)
        try host.register(selected, target: target, scripts: [
            script: "document.querySelector('p').textContent = 'approved'; return document.querySelector('p').textContent;",
        ])
        let service = try host.makeService(identity: identity) { _ in }
        let descriptor = try JSONDecoder().decode(Descriptor.self, from: service.descriptorJSON())
        XCTAssertEqual(descriptor.contracts, [Contract(name: "web.view", version: "v1", operations: [
            Operation(name: "view.describe"), Operation(name: "script.request"), Operation(name: "script.run"),
        ])])
        let selection = try await describe(service)
        XCTAssertEqual(selection.scriptIds, [script])
        XCTAssertEqual(selection.profiles, [.init(timing: "now", frames: "main", world: "isolated")])
        XCTAssertEqual(selection.futureProfiles, [])
        try await expectError("not_found", from: service, "view.describe", ["target": "control"])
        try await expectError("invalid", from: service, "script.request", [
            "handle": selection.handle, "scriptId": script, "source": "return 'unexpected';",
        ])
        try await expectError("denied", from: service, "script.request", ["handle": selection.handle, "scriptId": script])
        try await expectError("denied", from: service, "script.run", runInput(selection, "forged"))
        let before = try await marker(in: selected)
        XCTAssertEqual(before, "initial")
        allow = true
        let grant = try await request(service, selection)
        let run = try await invoke(service, "script.run", runInput(selection, grant))
        XCTAssertEqual(run["result"] as? String, "approved")
        let selectedMarker = try await marker(in: selected)
        let controlMarker = try await marker(in: control)
        XCTAssertEqual(selectedMarker, "approved")
        XCTAssertEqual(controlMarker, "initial")
        try await expectError("denied", from: service, "script.run", runInput(selection, grant))

        let revoked = try await request(service, selection)
        host.revokeGrants(for: target)
        try await expectError("denied", from: service, "script.run", runInput(selection, revoked))
        let expired = try await request(service, selection)
        try await Task.sleep(nanoseconds: 1_200_000_000)
        try await expectError("denied", from: service, "script.run", runInput(selection, expired))

        let stale = try await request(service, selection)
        // Use the same URL and leave the delegate alone. The document guard
        // rejects the grant inside WebKit even without a forwarded callback.
        try await load(selected)
        try await expectError("stale_handle", from: service, "script.run", runInput(selection, stale))
        let afterReload = try await marker(in: selected)
        XCTAssertEqual(afterReload, "initial")
        let next = try await describe(service)
        XCTAssertNotEqual(selection.handle, next.handle)
        let withdrawn = try await request(service, next)
        host.unregister(target: target)
        try await expectError("stale_handle", from: service, "script.run", runInput(next, withdrawn))
        try await expectError("not_found", from: service, "view.describe", ["target": target])
    }

    func testAppKeepsFutureScriptsAndDelegateUnderItsControl() async throws {
        let host = try AppWebViewHost { _ in false }
        attachViews()
        defer { host.close(); detachViews() }
        let owner = OwnerDelegate()
        selected.navigationDelegate = owner
        try await load(selected)
        let controller = selected.configuration.userContentController
        let original = WKUserScript(source: "window.hostScript = 1;", injectionTime: .atDocumentStart, forMainFrameOnly: true)
        let later = WKUserScript(source: "window.hostScript += 2;", injectionTime: .atDocumentEnd, forMainFrameOnly: true)
        controller.addUserScript(original)
        try host.register(selected, target: target, scripts: [script: "return null;"], exclusiveScriptController: controller)
        let start = record(id: "start", timing: "document-start", source: "window.beforeInline = !window.inlineRan;")
        let end = record(id: "end", timing: "document-end", source: "window.afterInline = window.inlineRan === true;")
        try host.replaceFutureScripts([start, end], target: target)
        controller.addUserScript(later)

        try await load(selected)
        let order = try await selected.evaluateJavaScript("window.beforeInline === true && window.afterInline === true")
        XCTAssertEqual(order as? Bool, true)
        try await load(control)
        let isolated = try await control.evaluateJavaScript("typeof window.beforeInline + '/' + typeof window.afterInline")
        XCTAssertEqual(isolated as? String, "undefined/undefined")
        let service = try host.makeService(identity: identity) { _ in }
        let selection = try await describe(service)
        XCTAssertEqual(selection.futureProfiles.map(\.timing), ["document-start", "document-start", "document-end", "document-end"])
        host.unregister(target: target)
        XCTAssertTrue(selected.navigationDelegate === owner)
        XCTAssertEqual(controller.userScripts.map(ObjectIdentifier.init), [original, later].map(ObjectIdentifier.init))
        try await load(selected)
        let removed = try await selected.evaluateJavaScript("typeof window.beforeInline + '/' + typeof window.afterInline")
        let kept = try await selected.evaluateJavaScript("window.hostScript")
        XCTAssertEqual(removed as? String, "undefined/undefined")
        XCTAssertEqual(kept as? Int, 3)
        XCTAssertGreaterThanOrEqual(owner.starts, 2)
    }

    private final class OwnerDelegate: NSObject, WKNavigationDelegate {
        var starts = 0
        func webView(_ webView: WKWebView, didStartProvisionalNavigation navigation: WKNavigation!) { starts += 1 }
    }

    private func record(id: String, timing: String, source: String) -> UserscriptRecord {
        let matches = ["https://example.test/*"]
        var record = UserscriptRecord(target: target, id: id, name: id, matches: matches, enabled: true,
            source: "// ==UserScript==\n// @run-at \(timing)\n// @match \(matches[0])\n// ==/UserScript==\n\(source)")
        record.revision = WebViewUserscripts.revision(of: record)
        return record
    }

    private func attachViews() {
        #if canImport(UIKit)
        let window = UIWindow(frame: UIScreen.main.bounds)
        let controller = UIViewController()
        let views = UIStackView(arrangedSubviews: [selected, control])
        views.axis = .vertical
        views.distribution = .fillEqually
        controller.view = views
        window.rootViewController = controller
        window.makeKeyAndVisible()
        self.window = window
        #endif
    }

    private func detachViews() {
        #if canImport(UIKit)
        window?.isHidden = true
        window = nil
        #endif
    }

    private func load(_ view: WKWebView) async throws {
        let document = UUID().uuidString
        view.loadHTMLString(
            "<p id='\(document)'>initial</p><script>window.inlineRan = true;</script>",
            baseURL: URL(string: "https://example.test/checkout")
        )
        let deadline = DispatchTime.now() + .seconds(30)
        while DispatchTime.now() < deadline {
            try await Task.sleep(nanoseconds: 50_000_000)
            if !view.isLoading,
               (try? await view.evaluateJavaScript("document.querySelector('p')?.id ?? ''")) as? String == document {
                return
            }
        }
        throw NSError(domain: "AppWebViewHostTests", code: 1, userInfo: [
            NSLocalizedDescriptionKey: "fixture document did not load (isLoading = \(view.isLoading), url = \(String(describing: view.url)))",
        ])
    }

    private func marker(in view: WKWebView) async throws -> String? {
        try await view.evaluateJavaScript("document.querySelector('p').textContent") as? String
    }

    private func describe(_ service: PeerService) async throws -> WebViewPeerContract.View {
        let data = try JSONSerialization.data(withJSONObject: try await invoke(service, "view.describe", ["target": target]))
        return try JSONDecoder().decode(WebViewPeerContract.View.self, from: data)
    }

    private func request(_ service: PeerService, _ selection: WebViewPeerContract.View) async throws -> String {
        let response = try await invoke(service, "script.request", ["handle": selection.handle, "scriptId": script])
        return try XCTUnwrap(response["grant"] as? String)
    }

    private func runInput(_ selection: WebViewPeerContract.View, _ grant: String) -> [String: String] {
        ["handle": selection.handle, "scriptId": script, "grant": grant]
    }

    private func expectError(_ code: String, from service: PeerService, _ operation: String, _ input: [String: String]) async throws {
        do {
            _ = try await invoke(service, operation, input)
            XCTFail("call succeeded; expected \(code)")
        } catch let error as RemoteError {
            XCTAssertEqual(error.code, code, error.message)
        }
    }

    private func invoke(_ service: PeerService, _ operation: String, _ input: [String: String]) async throws -> [String: Any] {
        let id = UUID().uuidString
        let format = ISO8601DateFormatter()
        format.formatOptions = [.withInternetDateTime, .withFractionalSeconds]
        let request: [String: Any] = [
            "apiVersion": "ext.io.pc/v1", "id": id, "deadline": format.string(from: Date().addingTimeInterval(5)),
            "plugin": ["id": identity.id, "revision": identity.revision], "contract": ["name": "web.view", "version": "v1"],
            "operation": operation, "payload": input,
        ]
        let response = try await service.invoke(JSONSerialization.data(withJSONObject: request))
        let object = try XCTUnwrap(try JSONSerialization.jsonObject(with: response) as? [String: Any])
        XCTAssertEqual(object["id"] as? String, id)
        if let error = object["error"] {
            throw try JSONDecoder().decode(RemoteError.self, from: JSONSerialization.data(withJSONObject: error))
        }
        return try XCTUnwrap(object["payload"] as? [String: Any])
    }
}
