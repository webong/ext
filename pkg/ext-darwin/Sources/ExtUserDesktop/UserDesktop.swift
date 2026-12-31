#if os(macOS)
import CExtLedger
import CExtPledge
import ExtSurface
import Foundation

/// An error of the desktop contract, by its stable code (`tests/fixtures/system/codes.json`).
public struct UserDesktopError: Error, Equatable, Sendable {
    public let code: String
    public let message: String

    public init(code: String, message: String) {
        self.code = code
        self.message = message
    }
}

/// The desktop the person at this Mac is already using, as `ext.system.surface.desktop/v1` attaches to
/// it: its windows, and what happens to them. It starts and ends nothing.
///
/// The ledger says what the desktop looks like, and the engine keeps the handles and the events
/// (`lib/pledge/surface.md`). A window's record is what `ext.system.surface/v1` takes as its target.
/// Listing needs no permission, and a record holds no title or content.
public final class UserDesktop {
    public static let contractName = "ext.system.surface.desktop"

    private let observer: Observer
    private var desktop: OpaquePointer?

    /// `features` says what the caller can do with these windows. It is asked at each look, on the thread
    /// of the call.
    public convenience init(features: @escaping () throws -> SurfaceSessionFeatures) throws {
        try self.init(features: features, look: collectWindows)
    }

    init(features: @escaping () throws -> SurfaceSessionFeatures, look: @escaping (Int64) throws -> Data) throws {
        observer = Observer(features: features, look: look)
        var options = ext_pledge_surface_user_options()
        options.struct_size = UInt32(MemoryLayout<ext_pledge_surface_user_options>.size)
        options.user = Unmanaged.passUnretained(observer).toOpaque()
        options.observe = { user, withinMS, reply in
            let observer = Unmanaged<Observer>.fromOpaque(user!).takeUnretainedValue()
            var code: Int32 = 0
            var text = Data()
            do {
                text = try observer.observe(withinMS: withinMS)
            } catch let error as UserDesktopError {
                (code, text) = (ext_pledge_surface_code_of(error.code), Data(error.message.utf8))
            } catch {
                (code, text) = (ext_pledge_surface_code_of("unavailable"), Data("the desktop could not be read".utf8))
            }
            text.withUnsafeBytes { ext_pledge_surface_reply_write(reply, $0.bindMemory(to: CChar.self).baseAddress, $0.count) }
            return code
        }
        let code = ext_pledge_surface_user_create(&options, &desktop)
        guard code == 0 else { throw UserDesktopError(status: code, message: "the desktop could not be set up") }
    }

    deinit { ext_pledge_surface_user_destroy(desktop) }

    /// Serves one call of the desktop contract. The request and the answer are JSON objects. Calls may
    /// run at once, so a `detach` ends a `wait`.
    public func call(operation: String, request: Data, withinMS: Int64) throws -> Data {
        var text: UnsafeMutablePointer<CChar>?
        var length = 0
        let code = request.withUnsafeBytes {
            ext_pledge_surface_user_call(desktop, Self.contractName, operation, $0.bindMemory(to: CChar.self).baseAddress, $0.count,
                                         withinMS, &text, &length)
        }
        defer { ext_pledge_free(text) }
        let answer = text.map { Data(bytes: $0, count: length) } ?? Data()
        guard code == 0 else { throw UserDesktopError(status: code, message: String(decoding: answer, as: UTF8.self)) }
        return answer
    }

    /// The observation ID of the window that `windows` or `wait` named with `handle`, or nil when it
    /// names none.
    public func windowID(handle: String) -> String? {
        var id: UnsafeMutablePointer<CChar>?
        guard ext_pledge_surface_user_window(desktop, handle, &id) == 0, let id else { return nil }
        defer { ext_pledge_free(id) }
        return String(cString: id)
    }
}

private final class Observer {
    let features: () throws -> SurfaceSessionFeatures
    let look: (Int64) throws -> Data

    init(features: @escaping () throws -> SurfaceSessionFeatures, look: @escaping (Int64) throws -> Data) {
        self.features = features
        self.look = look
    }

    func observe(withinMS: Int64) throws -> Data {
        guard var seen = try JSONSerialization.jsonObject(with: look(withinMS)) as? [String: Any] else {
            throw UserDesktopError(code: "unavailable", message: "the desktop could not be read")
        }
        for key in ["display_status", "window_status"] {
            let status = seen[key] as? [String: Any]
            let code: String
            switch status?["state"] as? String {
            case "complete", "partial": continue
            case "unsupported": code = "unsupported"
            case "permission-denied": code = "denied"
            default: code = "unavailable"
            }
            throw UserDesktopError(code: code, message: status?["detail"] as? String ?? "the desktop could not be read")
        }
        seen["features"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(features()))
        return try JSONSerialization.data(withJSONObject: seen)
    }
}

/// The ledger's look at every window there is.
private func collectWindows(withinMS: Int64) throws -> Data {
    var context = ext_ledger_context(canceled: 0, deadline_unix_ms: Int64(Date().timeIntervalSince1970 * 1_000) + withinMS)
    var output: UnsafeMutablePointer<CChar>?
    var length = 0
    let code = ext_ledger_collect(&context, "windows", &output, &length)
    defer { if let output { ext_ledger_free(output) } }
    guard code == Int32(EXT_LEDGER_OK.rawValue), let output else {
        throw UserDesktopError(code: String(cString: ext_ledger_code_name(code)), message: "the desktop could not be read")
    }
    return Data(bytes: output, count: length)
}

private extension UserDesktopError {
    init(status: Int32, message: String) {
        self.init(code: String(cString: ext_pledge_surface_code_name(status)), message: message)
    }
}
#endif
