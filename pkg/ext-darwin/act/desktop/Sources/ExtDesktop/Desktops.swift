import CExtPledge
import Foundation

/// The size of a desktop, in points.
public struct DesktopSize: Equatable, Sendable {
    public let width: Int
    public let height: Int
    public let scale: Double

    public init(width: Int, height: Int, scale: Double) {
        self.width = width
        self.height = height
        self.scale = scale
    }
}

/// Starts the machines that desktops run in, one each.
public protocol DesktopBackend: AnyObject {
    /// What isolates a desktop, as `create` reports it.
    var boundary: String { get }
    var maxDesktops: Int { get }
    /// Starts a machine and connects to the guest in it. A failure leaves nothing running.
    func open(size: DesktopSize, withinMS: Int64) throws -> DesktopMachine
}

/// A machine with a guest in it that serves the desktop contracts.
public protocol DesktopMachine: AnyObject {
    /// Whether the guest can still be called.
    var isRunning: Bool { get }
    /// Has the guest answer one call. The request and the answer are JSON objects.
    func call(contract: String, operation: String, request: Data, withinMS: Int64) throws -> Data
    /// Ends the machine and returns once it has ended. After a failure it can be called again.
    func stop() throws
}

/// The desktops of one provider: `ext.system.surface.desktop/v1`, with `ext.system.surface.session/v1`
/// and `ext.system.media/v1` for what is on them. The rules are the engine's (`lib/pledge/surface.md`).
public final class Desktops {
    public static let desktopContract = "ext.system.surface.desktop"
    public static let sessionContract = "ext.system.surface.session"
    public static let mediaContract = "ext.system.media"
    public static let maxCreateTimeoutMS = Int64(EXT_PLEDGE_SURFACE_MAX_CREATE_TIMEOUT_MS)

    private let provider: Provider
    private var pool: OpaquePointer?

    /// `variable` looks up what a launch names of the host's environment.
    public init(backend: DesktopBackend, variable: @escaping (String) -> String? = { ProcessInfo.processInfo.environment[$0] }) throws {
        provider = Provider(backend: backend, variable: variable)
        var options = ext_pledge_surface_desktops_options()
        options.struct_size = UInt32(MemoryLayout<ext_pledge_surface_desktops_options>.size)
        options.max_desktops = UInt32(clamping: backend.maxDesktops)
        options.user = Unmanaged.passUnretained(provider).toOpaque()
        options.open = { user, size, withinMS, machine, reply in
            answer(reply) {
                let size = DesktopSize(width: Int(size!.pointee.width), height: Int(size!.pointee.height), scale: size!.pointee.scale)
                machine!.pointee = Unmanaged.passRetained(Machine(try provided(user).backend.open(size: size, withinMS: withinMS))).toOpaque()
                return nil
            }
        }
        options.call = { _, machine, contract, operation, request, length, withinMS, reply in
            answer(reply) {
                try opened(machine).call(contract: String(cString: contract!), operation: String(cString: operation!),
                                         request: Data(bytes: request!, count: length), withinMS: withinMS)
            }
        }
        options.running = { _, machine in opened(machine).isRunning ? 1 : 0 }
        options.stop = { _, machine, reply in
            answer(reply) {
                try opened(machine).stop()
                return nil
            }
        }
        options.release = { _, machine in Unmanaged<Machine>.fromOpaque(machine!).release() }
        options.variable = { user, name in provided(user).value(String(cString: name!)) }
        let code = backend.boundary.withCString { boundary in
            options.boundary = boundary
            return ext_pledge_surface_desktops_create(&options, &pool)
        }
        guard code == 0 else { throw DesktopError(status: code, message: "the desktops could not be set up") }
    }

    deinit { destroyAll() }

    /// Serves one call of the three contracts. The request and the answer are JSON objects.
    public func call(contract: String, operation: String, request: Data, withinMS: Int64) throws -> Data {
        guard let pool else { throw DesktopError.unavailable("the desktops have ended") }
        var text: UnsafeMutablePointer<CChar>?
        var length = 0
        let code = request.withUnsafeBytes {
            ext_pledge_surface_desktops_call(pool, contract, operation, $0.bindMemory(to: CChar.self).baseAddress, $0.count, withinMS, &text, &length)
        }
        defer { ext_pledge_free(text) }
        let answer = text.map { Data(bytes: $0, count: length) } ?? Data()
        guard code == 0 else { throw DesktopError(status: code, message: String(decoding: answer, as: UTF8.self)) }
        return answer
    }

    /// Stops every desktop. No call may be running, and none is served after it.
    public func destroyAll() {
        ext_pledge_surface_desktops_destroy(pool)
        pool = nil
    }
}

private final class Provider {
    let backend: DesktopBackend
    private let variable: (String) -> String?
    private static let key = "app.ext.desktop.variable"

    init(backend: DesktopBackend, variable: @escaping (String) -> String?) {
        self.backend = backend
        self.variable = variable
    }

    /// The text lives until this thread asks for the next one, and the library copies it at once.
    func value(_ name: String) -> UnsafePointer<CChar>? {
        guard let text = variable(name) else { return nil }
        let held = NSMutableData(data: Data(text.utf8) + [0])
        Thread.current.threadDictionary[Self.key] = held
        return UnsafePointer(held.bytes.assumingMemoryBound(to: CChar.self))
    }
}

private final class Machine {
    let machine: DesktopMachine
    init(_ machine: DesktopMachine) { self.machine = machine }
}

private func provided(_ user: UnsafeMutableRawPointer?) -> Provider {
    Unmanaged<Provider>.fromOpaque(user!).takeUnretainedValue()
}

private func opened(_ machine: UnsafeMutableRawPointer?) -> DesktopMachine {
    Unmanaged<Machine>.fromOpaque(machine!).takeUnretainedValue().machine
}

/// Runs a callback and hands the library its answer, or its error's code and message.
private func answer(_ reply: OpaquePointer?, _ body: () throws -> Data?) -> Int32 {
    let code: Int32
    let text: Data
    do {
        text = try body() ?? Data()
        code = 0
    } catch let error as DesktopError {
        (code, text) = (ext_pledge_surface_code_of(error.code), Data(error.message.utf8))
    } catch {
        (code, text) = (ext_pledge_surface_code_of("unavailable"), Data(error.localizedDescription.utf8))
    }
    text.withUnsafeBytes { ext_pledge_surface_reply_write(reply, $0.bindMemory(to: CChar.self).baseAddress, $0.count) }
    return code
}

private extension DesktopError {
    init(status: Int32, message: String) {
        self.init(code: String(cString: ext_pledge_surface_code_name(status)), message: message)
    }
}
