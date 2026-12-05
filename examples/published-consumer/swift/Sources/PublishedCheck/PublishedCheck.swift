import ExtWeb
import ExtWebKit
import WebKit

/// Uses the attached WebKit API the way an app would, from the published package only.
@MainActor
public enum PublishedCheck {
    public struct Failure: Error, CustomStringConvertible {
        public let description: String
    }

    static func record(_ id: String, timing: String, rules: String) -> UserscriptRecord {
        var value = UserscriptRecord(target: "published", id: id, name: id,
            matches: ["https://example.com/*"], enabled: true,
            source: "// ==UserScript==\n// @run-at \(timing)\n// @match https://example.com/*\n\(rules)// ==/UserScript==\nwindow.\(id) = true;\n")
        value.revision = WebViewUserscripts.revision(of: value)
        return value
    }

    /// Returns the profiles the attachment reports; throws when the published API
    /// does not behave as documented.
    public static func run() throws -> [String] {
        let view = WKWebView(frame: .zero)
        let controller = view.configuration.userContentController
        let attachment = AttachedWebView(view, target: "published", exclusiveScriptController: controller)
        defer { attachment.close() }

        let profiles = attachment.userscriptProfiles.map { "\($0.timing.rawValue)/\($0.frames.rawValue)" }
        let expected = ["document-start/main", "document-start/all", "document-end/main", "document-end/all"]
        guard Set(profiles) == Set(expected) else { throw Failure(description: "profiles \(profiles)") }

        let start = record("start", timing: "document-start", rules: "")
        let end = record("end", timing: "document-end", rules: "// @noframes\n")
        try attachment.replaceProfiledUserscripts([start, end])
        guard controller.userScripts.map(\.injectionTime) == [.atDocumentStart, .atDocumentEnd] else {
            throw Failure(description: "registered \(controller.userScripts.map(\.injectionTime.rawValue))")
        }

        do {
            try attachment.replaceProfiledUserscripts([start, record("idle", timing: "document-idle", rules: "")])
            throw Failure(description: "document-idle was accepted")
        } catch let error as UserscriptError {
            guard error.code == "unsupported_profile" else { throw Failure(description: "document-idle: \(error.code)") }
        }
        guard controller.userScripts.count == 2 else { throw Failure(description: "a denied batch changed registrations") }

        // A view without an exclusive controller reports no future-document profiles.
        let shared = AttachedWebView(WKWebView(frame: .zero), target: "published")
        defer { shared.close() }
        guard shared.userscriptProfiles.isEmpty else { throw Failure(description: "shared controller reported profiles") }
        return profiles
    }
}
