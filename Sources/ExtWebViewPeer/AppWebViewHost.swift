import ExtPluginGuest
import ExtPluginPeer
import ExtWeb
import ExtWebKit
import Foundation
@preconcurrency import WebKit

/// The app owner's approval prompt concerns one reviewed script and document.
public struct WebViewApproval: Sendable {
    public let target: String
    public let scriptId: String
    public let documentURL: URL
}

/// Publishes selected app-owned views with the web.view/v1 contract.
/// The caller remains responsible for the views and their delegates.
@available(iOS 14, *)
@MainActor
public final class AppWebViewHost {
    public enum RegistrationError: Error {
        case closed, invalidTarget, invalidScripts, invalidGrantLifetime, viewAlreadyRegistered, tooManyViews, notRegistered
    }

    private struct Selection {
        let handle: String
        let document: AttachedWebView.ScriptDocument
    }

    private struct Grant {
        let handle: String
        let scriptId: String
        let expires: DispatchTime
    }

    private final class Entry {
        weak var view: WKWebView?
        let attachment: AttachedWebView
        let scripts: [String: String]
        var selection: Selection?
        var approvalEpoch = UUID()
        var grants: [String: Grant] = [:]

        init(view: WKWebView, attachment: AttachedWebView, scripts: [String: String]) {
            self.view = view
            self.attachment = attachment
            self.scripts = scripts
        }

        func revoke() {
            approvalEpoch = UUID()
            grants.removeAll()
        }
    }

    private let approve: @MainActor (WebViewApproval) async -> Bool
    private let grantTTLMilliseconds: UInt32
    private var entries: [String: Entry] = [:]
    private var pendingApprovals = 0
    private var closed = false

    public init(grantTTLMilliseconds: UInt32 = 30_000, approve: @escaping @MainActor (WebViewApproval) async -> Bool) throws {
        guard (1...60_000).contains(grantTTLMilliseconds) else { throw RegistrationError.invalidGrantLifetime }
        self.grantTTLMilliseconds = grantTTLMilliseconds
        self.approve = approve
    }

    /// Register the exact view and map reviewed IDs to synchronous JavaScript
    /// function bodies. A repeat target replaces its previous registration.
    /// Supply a script controller only if it belongs exclusively to this view.
    public func register(_ view: WKWebView, target: String, scripts: [String: String],
                         exclusiveScriptController: WKUserContentController? = nil) throws {
        guard !closed else { throw RegistrationError.closed }
        guard Self.validID(target) else { throw RegistrationError.invalidTarget }
        guard !scripts.isEmpty, scripts.count <= 64,
              scripts.allSatisfy({ Self.validID($0.key) && !$0.value.isEmpty && $0.value.utf8.count <= 1 << 20 }),
              scripts.values.reduce(0, { $0 + $1.utf8.count }) <= 1 << 20 else {
            throw RegistrationError.invalidScripts
        }
        guard entries[target] != nil || entries.count < 64 else { throw RegistrationError.tooManyViews }
        guard !entries.contains(where: { $0.key != target && $0.value.view === view }) else {
            throw RegistrationError.viewAlreadyRegistered
        }
        let attachment = AttachedWebView(view, target: target, exclusiveScriptController: exclusiveScriptController)
        unregister(target: target)
        entries[target] = Entry(view: view, attachment: attachment, scripts: scripts)
    }

    /// Removes peer access and any future scripts installed through this view
    /// registration. The view stays available for the app.
    public func unregister(target: String) {
        guard let entry = entries.removeValue(forKey: target) else { return }
        entry.revoke()
        entry.attachment.close()
    }

    /// Forward main-frame navigation starts and renderer termination here
    /// from the app's delegate, including same-URL reloads.
    public func invalidateNavigation(target: String) {
        guard let entry = entries[target] else { return }
        entry.attachment.invalidateNavigation()
        entry.selection = nil
        entry.revoke()
    }

    /// Revokes unused grants and pending approvals for the selected view.
    public func revokeGrants(for target: String) {
        entries[target]?.revoke()
    }

    /// Local app API for reviewed document-start/end registrations. Remote
    /// callers only get the current-document, script-by-ID operation.
    public func replaceFutureScripts(_ scripts: [UserscriptRecord], target: String) throws {
        guard let entry = entries[target] else { throw RegistrationError.notRegistered }
        try entry.attachment.replaceProfiledUserscripts(scripts)
    }

    public func close() {
        closed = true
        for target in Array(entries.keys) { unregister(target: target) }
    }

    /// Supply the app's admission policy for every capability call. Use the
    /// resulting service with the local peer host or the app's own transport.
    public func makeService(identity: Identity, authorize: @escaping @Sendable (Call) async throws -> Void) throws -> PeerService {
        guard !closed else { throw RegistrationError.closed }
        let operations = [WebViewPeerContract.describe, WebViewPeerContract.requestScript, WebViewPeerContract.runScript]
        let descriptor = Descriptor(identity: identity, contracts: [
            Contract(name: WebViewPeerContract.name, version: WebViewPeerContract.version,
                     operations: operations.map { Operation(name: $0) }),
        ])
        return try PeerService(descriptor: descriptor, authorize: authorize) { [weak self] call in
            guard let self else { throw RemoteError(code: "closed", message: "view host is closed") }
            return try await self.invoke(call)
        }
    }

    private func invoke(_ call: Call) async throws -> Data {
        guard !closed else { throw RemoteError(code: "closed", message: "view host is closed") }
        try call.checkDeadline()
        guard call.payload.count <= 1_024,
              let fields = try? JSONSerialization.jsonObject(with: call.payload) as? [String: String] else {
            throw Self.invalidInput
        }
        do {
            switch call.operation {
            case WebViewPeerContract.describe:
                guard fields.count == 1, let target = fields["target"], Self.validID(target) else { throw Self.invalidInput }
                return try JSONEncoder().encode(try await describe(target: target, call: call))
            case WebViewPeerContract.requestScript:
                guard fields.count == 2, let handle = fields["handle"], let script = fields["scriptId"],
                      Self.validID(script) else { throw Self.invalidInput }
                return try JSONEncoder().encode(try await requestScript(handle: handle, script: script, call: call))
            case WebViewPeerContract.runScript:
                guard fields.count == 3, let handle = fields["handle"], let grant = fields["grant"],
                      let script = fields["scriptId"], Self.validID(script) else { throw Self.invalidInput }
                return try await runScript(handle: handle, grant: grant, script: script, call: call)
            default:
                throw RemoteError(code: "unsupported", message: "unsupported view operation")
            }
        } catch AttachedWebView.AttachmentError.closed {
            throw Self.staleHandle
        } catch AttachedWebView.AttachmentError.staleNavigation {
            throw Self.staleHandle
        } catch AttachedWebView.AttachmentError.injectionFailed {
            try call.checkDeadline()
            throw RemoteError(code: "operation_failed", message: "WebView evaluation failed")
        }
    }

    private func describe(target: String, call: Call) async throws -> WebViewPeerContract.View {
        guard let entry = entries[target], entry.view != nil else {
            throw RemoteError(code: "not_found", message: "view is not registered")
        }
        let document = try await entry.attachment.bindScriptDocument(timeoutMilliseconds: call.remainingMilliseconds)
        try call.checkDeadline()
        guard entries[target] === entry else { throw Self.staleHandle }
        if entry.selection?.document != document {
            entry.revoke()
            entry.selection = Selection(handle: UUID().uuidString, document: document)
        }
        guard let selection = entry.selection else { throw Self.staleHandle }
        let profiles = [WebViewPeerContract.Profile(timing: "now", frames: "main", world: "isolated")]
        let futureProfiles = entry.attachment.userscriptProfiles.map {
            WebViewPeerContract.Profile(timing: $0.timing.rawValue, frames: $0.frames.rawValue, world: "page")
        }
        return WebViewPeerContract.View(handle: selection.handle, scriptIds: entry.scripts.keys.sorted(),
                                       profiles: profiles, futureProfiles: futureProfiles)
    }

    private func requestScript(handle: String, script: String, call: Call) async throws -> WebViewPeerContract.Grant {
        let (entry, selection) = try select(handle: handle)
        guard entry.scripts[script] != nil else { throw Self.denied }
        guard pendingApprovals < 64 else { throw Self.capacity }
        pendingApprovals += 1
        defer { pendingApprovals -= 1 }
        let epoch = entry.approvalEpoch
        try await entry.attachment.checkScriptDocument(selection.document, timeoutMilliseconds: call.remainingMilliseconds)
        try call.checkDeadline()
        guard entry.approvalEpoch == epoch else { throw Self.denied }
        let approved = await approve(WebViewApproval(target: entry.attachment.target, scriptId: script, documentURL: selection.document.url))
        try call.checkDeadline()
        guard approved else { throw Self.denied }
        try await entry.attachment.checkScriptDocument(selection.document, timeoutMilliseconds: call.remainingMilliseconds)
        try call.checkDeadline()
        guard entry.selection?.handle == handle, entries[entry.attachment.target] === entry else { throw Self.staleHandle }
        guard entry.approvalEpoch == epoch else { throw Self.denied }
        let now = DispatchTime.now()
        entry.grants = entry.grants.filter { $0.value.expires > now }
        guard entry.grants.count < 64 else { throw Self.capacity }
        let grant = UUID().uuidString
        entry.grants[grant] = Grant(handle: handle, scriptId: script, expires: now + .milliseconds(Int(grantTTLMilliseconds)))
        return WebViewPeerContract.Grant(grant: grant)
    }

    private func runScript(handle: String, grant token: String, script: String, call: Call) async throws -> Data {
        let (entry, selection) = try select(handle: handle)
        guard let grant = entry.grants[token], grant.handle == handle, grant.scriptId == script,
              let source = entry.scripts[script] else { throw Self.denied }
        entry.grants.removeValue(forKey: token)
        guard grant.expires > .now() else { throw Self.denied }
        try call.checkDeadline()
        let result = try await entry.attachment.evaluateScriptDocument(selection.document, source: source,
                                                                        timeoutMilliseconds: call.remainingMilliseconds)
        try call.checkDeadline()
        return result
    }

    private func select(handle: String) throws -> (Entry, Selection) {
        guard let entry = entries.values.first(where: { $0.selection?.handle == handle }),
              entry.view != nil, let selection = entry.selection else { throw Self.staleHandle }
        return (entry, selection)
    }

    private static func validID(_ value: String) -> Bool {
        (1...128).contains(value.utf8.count) && value.utf8.allSatisfy {
            (65...90).contains($0) || (97...122).contains($0) || (48...57).contains($0) || [45, 46, 95].contains($0)
        }
    }

    private static let invalidInput = RemoteError(code: "invalid", message: "invalid view operation payload")
    private static let staleHandle = RemoteError(code: "stale_handle", message: "view or document is no longer selected")
    private static let denied = RemoteError(code: "denied", message: "script grant was denied or is no longer valid")
    private static let capacity = RemoteError(code: "capacity", message: "too many pending WebView script approvals")
}
