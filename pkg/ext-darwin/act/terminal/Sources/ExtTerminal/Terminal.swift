#if os(macOS)
import CExtPledge
import Foundation

/// A program in a pseudo-terminal of its own. The engine starts it, confines it when it is given a grant,
/// and ends everything that was started in the terminal. Nothing here draws.
///
/// One thread may read while another types and resizes. `end` may be called from either.
public final class Terminal: @unchecked Sendable {
    public struct Size: Equatable, Sendable {
        public var columns: UInt16
        public var rows: UInt16
        public init(columns: UInt16, rows: UInt16) {
            self.columns = columns
            self.rows = rows
        }
    }

    /// What to run. The program gets this environment and nothing of the caller's.
    public struct Launch {
        /// By absolute path.
        public var executable: String
        public var arguments: [String]
        /// `NAME=value` entries.
        public var environment: [String]
        public var directory: String?
        /// The engine's `sandbox` field as a JSON object: `grant`, and maybe `accept`, `driver` and `secrets`.
        public var sandbox: [String: Any]?
        public init(executable: String, arguments: [String] = [], environment: [String] = [],
                    directory: String? = nil, sandbox: [String: Any]? = nil) {
            self.executable = executable
            self.arguments = arguments
            self.environment = environment
            self.directory = directory
            self.sandbox = sandbox
        }
    }

    /// Why no program runs.
    public enum Failure: Error, Equatable, Sendable {
        /// The program cannot be started so.
        case invalid
        /// The grant does not let the program run.
        case denied
        /// This machine does not enforce what the grant asks.
        case unsupported
        /// There is no terminal to be had, or the program did not start.
        case io
    }

    public let processID: pid_t
    /// What confines the program, as the engine reports it: a JSON object.
    public let boundary: Data

    private let fd: Int32
    // The program's side, kept open: when the last one that has it open exits, macOS now and then drops
    // what was written and not yet read.
    private let held: Int32
    private let lock = NSLock()
    private var graph: UInt64  // the engine's, which holds the one program; 0 once it is ended

    public init(_ launch: Launch, size: Size) throws {
        let sides = try Terminal.openPair(size)
        var config: [String: Any] = ["executable": launch.executable, "arguments": launch.arguments,
                                     "environment": launch.environment, "terminal": Int(sides.program)]
        config["directory"] = launch.directory
        config["sandbox"] = launch.sandbox
        var opened: UInt64 = 0
        do {
            guard JSONSerialization.isValidJSONObject(config) else { throw Failure.invalid }
            let text = try JSONSerialization.data(withJSONObject: config)
            let commands = Data(#"{"object":"execution_graph","mode":"commands"}"#.utf8)
            try Terminal.check(commands.withUnsafeBytes {
                ext_pledge_open($0.bindMemory(to: CChar.self).baseAddress, $0.count, &opened)
            })
            _ = try Terminal.ask(opened, "process_start", text)
            let state = try Terminal.state(opened)
            guard let pid = (state["pid"] as? NSNumber)?.int32Value else { throw Failure.io }
            processID = pid
            boundary = try Terminal.ask(opened, "process_boundary", Terminal.program)
        } catch {
            if opened != 0 { ext_pledge_close(opened) }
            close(sides.program)
            close(sides.ours)
            throw error
        }
        graph = opened
        fd = sides.ours
        held = sides.program
    }

    deinit {
        end()
        close(held)
        close(fd)
    }

    /// Whether this machine can confine a program to a grant at all. A particular one may still be refused.
    public static var canConfine: Bool {
        guard let answer = try? ask(0, "sandbox_drivers", Data("{}".utf8)),
              let drivers = try? JSONSerialization.jsonObject(with: answer) as? [[String: Any]]
        else { return false }
        return drivers.contains {
            let enforced = ($0["classes"] as? [String: Any])?["filesystem"] as? [String: Any]
            return enforced?["enforced"] as? Bool == true
        }
    }

    /// What the program wrote: empty when nothing came within `timeout`, nil when the terminal is gone, or
    /// was ended, and everything is read. That can be a moment before `exitCode` is known.
    public func read(atMost count: Int = 65536, timeout: TimeInterval) -> Data? {
        var data = Data(count: count)
        var waited = false
        while true {
            let n = data.withUnsafeMutableBytes { Darwin.read(fd, $0.baseAddress, count) }
            if n > 0 { return data.prefix(n) }
            if n < 0, errno == EINTR { continue }
            if n == 0 || errno != EAGAIN || isEnded { return nil }
            if waited || !wait(for: POLLIN, timeout) { return Data() }
            waited = true
        }
    }

    /// Types. Returns how much was taken within `timeout`, which is less than all when the program does not
    /// read, or nil when the terminal takes no more.
    public func write(_ data: Data, timeout: TimeInterval) -> Int? {
        let end = DispatchTime.now().uptimeNanoseconds + UInt64(max(0, timeout) * 1e9)
        var done = 0
        while done < data.count {
            let n = data.withUnsafeBytes { Darwin.write(fd, $0.baseAddress! + done, data.count - done) }
            if n > 0 {
                done += n
            } else if n < 0, errno == EAGAIN {
                let now = DispatchTime.now().uptimeNanoseconds
                if now >= end { break }
                _ = wait(for: POLLOUT, min(1, Double(end - now) / 1e9))
            } else if n == 0 || errno != EINTR {
                return done > 0 ? done : nil
            }
        }
        return done
    }

    /// The program hears of it by SIGWINCH.
    @discardableResult
    public func resize(_ size: Size) -> Bool { Terminal.set(size, of: fd) }

    /// nil while the program runs and once it was ended; else its exit code, or 128 and the signal that
    /// ended it.
    public var exitCode: Int32? {
        lock.lock()
        defer { lock.unlock() }
        guard graph != 0, let code = (try? Terminal.state(graph))?["exit"] as? NSNumber, code.int32Value >= 0 else { return nil }
        return code.int32Value
    }

    /// Tells the program that its terminal is going, as closing a terminal window does (SIGHUP). It may end,
    /// or not. What it writes is still read.
    public func hangUp() {
        lock.lock()
        defer { lock.unlock() }
        // The engine keeps the program until it is ended, so the number is still its own. A stopped one
        // hears nothing until it goes on.
        guard graph != 0 else { return }
        for group in Set([processID, tcgetpgrp(fd)]) where group > 1 {
            kill(-group, SIGHUP)
            kill(-group, SIGCONT)
        }
    }

    /// Ends everything that runs in the terminal. What was written is still read. The exit code is then no
    /// longer known, so ask before.
    public func end() {
        lock.lock()
        let ended = graph
        graph = 0
        lock.unlock()
        if ended != 0 { ext_pledge_close(ended) }
    }

    private var isEnded: Bool {
        lock.lock()
        defer { lock.unlock() }
        return graph == 0
    }

    private func wait(for events: Int32, _ timeout: TimeInterval) -> Bool {
        var p = pollfd(fd: fd, events: Int16(events), revents: 0)
        return poll(&p, 1, Int32(max(0, min(timeout, 1e6)) * 1000)) > 0
    }

    // The graph holds one program, so its id is 1.
    private static let program = Data(#"{"id":1}"#.utf8)

    private static func state(_ graph: UInt64) throws -> [String: Any] {
        guard let state = try JSONSerialization.jsonObject(with: ask(graph, "process_poll", program)) as? [String: Any]
        else { throw Failure.io }
        return state
    }

    private static func ask(_ graph: UInt64, _ operation: String, _ input: Data) throws -> Data {
        var out: UnsafeMutablePointer<CChar>?
        var length = 0
        let status = input.withUnsafeBytes {
            ext_pledge_call(graph, operation, $0.bindMemory(to: CChar.self).baseAddress, $0.count, &out, &length)
        }
        defer { ext_pledge_free(out) }
        try check(status)
        guard let out else { throw Failure.io }
        return Data(bytes: out, count: length)
    }

    private static func check(_ status: ext_pledge_status) throws {
        switch status {
        case ext_pledge_status(EXT_PLEDGE_OK): return
        case ext_pledge_status(EXT_PLEDGE_INVALID): throw Failure.invalid
        case ext_pledge_status(EXT_PLEDGE_DENIED): throw Failure.denied
        case ext_pledge_status(EXT_PLEDGE_UNSUPPORTED): throw Failure.unsupported
        default: throw Failure.io
        }
    }

    private static func set(_ size: Size, of fd: Int32) -> Bool {
        var size = winsize(ws_row: size.rows, ws_col: size.columns, ws_xpixel: 0, ws_ypixel: 0)
        return size.ws_row > 0 && size.ws_col > 0 && ioctl(fd, TIOCSWINSZ, &size) == 0
    }

    private static func openPair(_ size: Size) throws -> (ours: Int32, program: Int32) {
        guard size.columns > 0, size.rows > 0 else { throw Failure.invalid }
        var ours: Int32 = -1
        // When several are opened at once the kernel now and then lets its own "do that again" (-6) out.
        for _ in 0..<10 where ours < 0 { ours = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC) }
        guard ours >= 0 else { throw Failure.io }
        var name = [CChar](repeating: 0, count: 128)
        if grantpt(ours) == 0, unlockpt(ours) == 0, ptsname_r(ours, &name, name.count) == 0 {
            let program = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC)
            // A size is taken only once the program's side is open.
            if program >= 0 {
                if set(size, of: program), fcntl(ours, F_SETFL, fcntl(ours, F_GETFL) | O_NONBLOCK) == 0 { return (ours, program) }
                close(program)
            }
        }
        close(ours)
        throw Failure.io
    }
}
#endif
