import ExtWeb
import Foundation
@preconcurrency import WebKit

/// Script and cookie operations on a caller-owned view. The caller owns the
/// view, its configuration and delegates, and the decision to run reviewed code.
@MainActor
public final class AttachedWebView {
    public enum AttachmentError: Error {
        case closed, documentStartUnavailable, injectionFailed, staleNavigation
    }

    /// A specific loaded main-frame document in this attachment.
    public struct ScriptDocument: Equatable, Sendable {
        public let url: URL
        fileprivate let epoch: UUID
        fileprivate let token: String
    }

    public let target: String
    private weak var view: WKWebView?
    private weak var scriptController: WKUserContentController?
    private var scripts: [WKUserScript] = []
    // Keep the world alive across the binding check and subsequent execution.
    // The enclosing workspace also supports iOS 13, before WKContentWorld.
    private let scriptWorld: AnyObject?
    private var documentEpoch = UUID()
    private struct Injection {
        let continuation: CheckedContinuation<String?, Error>
        let timeout: Task<Void, Never>
    }
    private var injections: [UUID: Injection] = [:]

    /// Enable future scripts only with the view's actual controller and only if
    /// it belongs exclusively to this view. WebKit applies scripts to every view
    /// sharing a controller and provides no public way to check for sharing.
    public init(_ view: WKWebView, target: String, exclusiveScriptController: WKUserContentController? = nil) {
        self.view = view
        self.target = target
        self.scriptController = exclusiveScriptController
        if #available(iOS 14, *) {
            self.scriptWorld = WKContentWorld.world(name: "ext.view." + UUID().uuidString)
        } else {
            self.scriptWorld = nil
        }
    }

    public var scriptCapabilities: WebViewCapabilities {
        let attached = view != nil
        let future = view.map { $0.configuration.userContentController === scriptController } ?? false
        return WebViewCapabilities(
            currentPage: ScriptExecutionCapability(supported: attached, frames: attached ? ["main"] : [],
                runAt: attached ? ["now"] : [], worlds: attached ? ["page"] : [], rejectsStaleNavigation: attached),
            futureDocuments: ScriptExecutionCapability(supported: future, frames: future ? ["all"] : [],
                runAt: future ? ["document-start"] : [], worlds: future ? ["page"] : []))
    }

    /// The exact v1 profiles this controller supports for future documents.
    public var userscriptProfiles: [WebViewUserscripts.Profile] {
        guard scriptCapabilities.futureDocuments.supported else { return [] }
        return [.documentStart, .documentEnd].flatMap { timing in
            [.main, .all].map { frames in WebViewUserscripts.Profile(timing: timing, frames: frames) }
        }
    }

    /// Replaces this attachment's registrations for future documents. Host
    /// scripts and message handlers retain their identities and relative order.
    public func replaceUserscripts(_ records: [UserscriptRecord]) throws {
        _ = try requireView()
        let sources = try WorkspaceScripts.prepare(records, target: target)
        try replaceScripts(sources.map { WKUserScript(source: $0, injectionTime: .atDocumentStart, forMainFrameOnly: false) })
    }

    /// Replaces this attachment's future scripts with reviewed v1 records.
    public func replaceProfiledUserscripts(_ records: [UserscriptRecord]) throws {
        _ = try requireView()
        let registrations = try WebViewUserscripts.prepare(records, target: target, supported: userscriptProfiles)
        let next = try registrations.map { registration in
            let timing: WKUserScriptInjectionTime
            switch registration.profile.timing {
            case .documentStart: timing = .atDocumentStart
            case .documentEnd: timing = .atDocumentEnd
            case .documentIdle: throw AttachmentError.documentStartUnavailable
            }
            return WKUserScript(source: registration.source, injectionTime: timing,
                                forMainFrameOnly: registration.profile.frames == .main)
        }
        try replaceScripts(next)
    }

    private func replaceScripts(_ next: [WKUserScript]) throws {
        let view = try requireView()
        if next.isEmpty && scripts.isEmpty { return }
        guard let controller = scriptController, controller === view.configuration.userContentController else {
            throw AttachmentError.documentStartUnavailable
        }
        removeScripts()
        scripts = next
        scripts.forEach(controller.addUserScript)
    }

    private func removeScripts() {
        defer { scripts.removeAll() }
        guard !scripts.isEmpty, let controller = scriptController else { return }
        let owned = Set(scripts.map(ObjectIdentifier.init))
        let existing = controller.userScripts
        let retained = existing.filter { !owned.contains(ObjectIdentifier($0)) }
        guard retained.count != existing.count else { return }
        // WebKit's public API removes scripts as a group. Restore the live
        // list minus our own entries, including scripts the host added later.
        controller.removeAllUserScripts()
        retained.forEach(controller.addUserScript)
    }

    /// Reads native records from the attached view's website data store.
    public func cookies(for site: String, completion: @escaping @MainActor @Sendable ([HTTPCookie]) -> Void) throws {
        let view = try requireView()
        let url = try parseSite(site)
        view.configuration.websiteDataStore.httpCookieStore.getAllCookies { cookies in
            let now = Date()
            completion(cookies.filter { cookie in
                CookieRules.domainMatches(siteHost: url.hostname, cookieDomain: cookie.domain)
                    && CookieRules.pathMatches(requestPath: url.escapedPath, cookiePath: cookie.path)
                    && (!cookie.isSecure || url.scheme == "https")
                    && (cookie.expiresDate.map { $0 > now } ?? true)
            })
        }
    }

    /// Accepted cookie operations may finish after the attachment is closed.
    public func setCookie(_ bundle: CookieBundle, completion: @escaping @MainActor @Sendable () -> Void) throws {
        let view = try requireView()
        let cookie = try WorkspaceCookies.native(bundle)
        view.configuration.websiteDataStore.httpCookieStore.setCookie(cookie, completionHandler: completion)
    }

    /// Deletes exactly a native record from this store.
    public func deleteCookie(_ cookie: HTTPCookie, completion: @escaping @MainActor @Sendable () -> Void) throws {
        let view = try requireView()
        view.configuration.websiteDataStore.httpCookieStore.delete(cookie, completionHandler: completion)
    }

    /// Executes reviewed source in the current main frame's page world.
    /// Completion covers synchronous evaluation. Promises are not awaited.
    public func inject(_ source: String) async throws {
        let view = try requireView()
        guard !source.isEmpty, source.utf8.count <= 1 << 20 else {
            throw AttachmentError.injectionFailed
        }
        _ = try await evaluate(on: view, timeoutMilliseconds: 30_000) { complete in
            view.evaluateJavaScript(source + "\n;void 0;") { _, error in complete(nil, error) }
        }
    }

    /// Takes a document identity from a private WebKit content world. It is
    /// stable for the current document and inaccessible to page JavaScript.
    @available(iOS 14, *)
    public func bindScriptDocument(timeoutMilliseconds: UInt32) async throws -> ScriptDocument {
        let view = try requireView()
        guard !view.isLoading, let url = view.url else { throw AttachmentError.staleNavigation }
        let epoch = documentEpoch
        let result = try await evaluateBound(on: view, timeoutMilliseconds: timeoutMilliseconds, body: """
            if (!globalThis.extBinding || globalThis.extBinding.epoch !== epoch || globalThis.extBinding.document !== document) {
                globalThis.extBinding = { epoch, token, document };
            }
            return globalThis.extBinding.token;
            """, arguments: ["epoch": epoch.uuidString, "token": UUID().uuidString])
        guard let token = result, !view.isLoading, epoch == documentEpoch else { throw AttachmentError.staleNavigation }
        return ScriptDocument(url: url, epoch: epoch, token: token)
    }

    /// Confirms the document is still current without evaluating app source.
    @available(iOS 14, *)
    public func checkScriptDocument(_ document: ScriptDocument, timeoutMilliseconds: UInt32) async throws {
        _ = try await evaluateDocument(document, timeoutMilliseconds: timeoutMilliseconds, body: "return 'current';")
    }

    /// Evaluates an app-reviewed synchronous function body with the main
    /// frame's DOM in the private content world and returns its JSON result.
    @available(iOS 14, *)
    public func evaluateScriptDocument(_ document: ScriptDocument, source: String, timeoutMilliseconds: UInt32) async throws -> Data {
        guard !source.isEmpty, source.utf8.count <= 1 << 20 else { throw AttachmentError.injectionFailed }
        let result = try await evaluateDocument(document, timeoutMilliseconds: timeoutMilliseconds, body: """
            const value = (() => {
            \(source)
            })();
            if (value instanceof Promise) throw new Error("script must be synchronous");
            const json = JSON.stringify({ result: value === undefined ? null : value });
            if (json.length > 65536) throw new Error("script result is too large");
            return json;
            """)
        let bytes = Data(result.utf8)
        guard bytes.count <= 65_536,
              let object = try? JSONSerialization.jsonObject(with: bytes) as? [String: Any],
              object["result"] != nil else {
            throw AttachmentError.injectionFailed
        }
        return bytes
    }

    @available(iOS 14, *)
    private func evaluateDocument(_ document: ScriptDocument, timeoutMilliseconds: UInt32, body: String) async throws -> String {
        let view = try requireView()
        guard !view.isLoading, view.url == document.url, documentEpoch == document.epoch else {
            throw AttachmentError.staleNavigation
        }
        // Guard inside the same evaluation as the reviewed function. A
        // navigation can happen after WebKit accepts the message.
        let result = try await evaluateBound(on: view, timeoutMilliseconds: timeoutMilliseconds, body: """
            const binding = globalThis.extBinding;
            if (!binding || binding.token !== expected || binding.document !== document) return null;
            \(body)
            """, arguments: ["expected": document.token])
        guard let result, !view.isLoading, documentEpoch == document.epoch else { throw AttachmentError.staleNavigation }
        return result
    }

    @available(iOS 14, *)
    private func evaluateBound(on view: WKWebView, timeoutMilliseconds: UInt32,
                               body: String, arguments: [String: Any]) async throws -> String? {
        guard let world = scriptWorld as? WKContentWorld else { throw AttachmentError.injectionFailed }
        return try await evaluate(on: view, timeoutMilliseconds: timeoutMilliseconds) { complete in
            view.callAsyncJavaScript(body, arguments: arguments, in: nil, in: world) { result in
                switch result {
                case .success(let value): complete(value as? String, nil)
                case .failure(let error): complete(nil, error)
                }
            }
        }
    }

    private func evaluate(on view: WKWebView, timeoutMilliseconds: UInt32,
                          submit: (@escaping (String?, Error?) -> Void) -> Void) async throws -> String? {
        guard injections.count < 64, timeoutMilliseconds > 0 else { throw AttachmentError.injectionFailed }
        let url = view.url
        let id = UUID()
        return try await withCheckedThrowingContinuation { continuation in
            let timeout = Task { @MainActor [weak self] in
                do { try await Task.sleep(nanoseconds: UInt64(timeoutMilliseconds) * 1_000_000) } catch { return }
                self?.finish(id, error: .injectionFailed)
            }
            injections[id] = Injection(continuation: continuation, timeout: timeout)
            submit { [weak self] result, error in
                guard let self else { return }
                guard let current = self.view else { self.finish(id, error: .closed); return }
                if current.url != url { self.finish(id, error: .staleNavigation) }
                else { self.finish(id, result: result, error: error == nil ? nil : .injectionFailed) }
            }
        }
    }

    /// Forward main-frame navigation starts and renderer invalidation from the
    /// host, including same-URL reloads. Submitted JavaScript cannot be recalled.
    public func invalidateNavigation() {
        documentEpoch = UUID()
        for id in Array(injections.keys) { finish(id, error: .staleNavigation) }
    }

    /// Detaches without stopping navigation or destroying the view.
    public func close() {
        view = nil
        removeScripts()
        scriptController = nil
        for id in Array(injections.keys) { finish(id, error: .closed) }
    }

    private func requireView() throws -> WKWebView {
        guard let view else { throw AttachmentError.closed }
        return view
    }

    private func finish(_ id: UUID, result: String? = nil, error: AttachmentError?) {
        guard let pending = injections.removeValue(forKey: id) else { return }
        pending.timeout.cancel()
        if let error { pending.continuation.resume(throwing: error) }
        else { pending.continuation.resume(returning: result) }
    }
}
