import CExtPledge
import Foundation

/// Why a stream did not do what its work asked.
public enum EventStreamError: Error, Equatable, Sendable {
    /// Not one JSON value of at most 1 MiB and 60 levels.
    case invalid
    /// The stream keeps as many items as it may, and the host acknowledged none in time.
    case full
    /// No input came in time.
    case empty
    /// No input is left and the host asked the work to end.
    case stopped
    /// The host closed the stream, or its work has returned.
    case closed
}

/// The work's side of one event stream. It may be used from several threads. Once the work has
/// returned every method throws `closed`.
public final class EventStream: @unchecked Sendable {
    // How often a thread that waits looks whether the work has returned meanwhile.
    private static let slice: UInt32 = 250

    public let id: String
    private let raw: OpaquePointer
    private let condition = NSCondition()
    private var users = 0
    private var over = false
    private var asked = false
    private var told = false
    private var hooks: [@Sendable () -> Void] = []

    fileprivate init(_ raw: OpaquePointer) {
        self.raw = raw
        id = String(cString: ext_pledge_event_stream_id(raw))
    }

    /// Adds one item. While the stream keeps as many as it may, this waits for the host to acknowledge
    /// some, so the work slows to the host's pace, or for `timeout` seconds and throws `full`. A stopped
    /// stream may still be written to.
    public func write<T: Encodable>(_ value: T, timeout: TimeInterval? = nil) throws {
        try write(json: try JSONEncoder().encode(value), timeout: timeout)
    }

    /// Adds one item given as JSON text.
    public func write(json: Data, timeout: TimeInterval? = nil) throws {
        _ = try wait(timeout, or: .full) { raw, milliseconds in
            let status = json.withUnsafeBytes {
                ext_pledge_event_stream_write(raw, $0.bindMemory(to: UInt8.self).baseAddress, $0.count, milliseconds)
            }
            switch status {
            case ext_pledge_status(EXT_PLEDGE_OK): return true
            case ext_pledge_status(EXT_PLEDGE_CAPACITY): return nil
            case ext_pledge_status(EXT_PLEDGE_CLOSED): throw EventStreamError.closed
            case ext_pledge_status(EXT_PLEDGE_INVALID): throw EventStreamError.invalid
            default: throw GuestError.engine(status)
            }
        }
    }

    /// Takes the next value the host sent, as JSON text, waiting for one or for `timeout` seconds.
    public func input(timeout: TimeInterval? = nil) throws -> Data {
        try wait(timeout, or: .empty) { raw, milliseconds in
            var out = ext_pledge_buffer(data: nil, len: 0)
            defer { ext_pledge_buffer_free(&out) }
            let status = ext_pledge_event_stream_input(raw, milliseconds, &out)
            switch status {
            case ext_pledge_status(EXT_PLEDGE_OK): return Data(bytes: out.data, count: out.len)
            case ext_pledge_status(EXT_PLEDGE_TIMEOUT): return nil
            case ext_pledge_status(EXT_PLEDGE_CANCELED): throw EventStreamError.stopped
            case ext_pledge_status(EXT_PLEDGE_CLOSED): throw EventStreamError.closed
            default: throw GuestError.engine(status)
            }
        }
    }

    /// Takes the next value the host sent, decoded.
    public func input<T: Decodable>(as type: T.Type, timeout: TimeInterval? = nil) throws -> T {
        try JSONDecoder().decode(type, from: try input(timeout: timeout))
    }

    /// Whether the host stopped or closed the stream.
    public var isStopping: Bool {
        condition.lock()
        defer { condition.unlock() }
        return over ? asked : ext_pledge_event_stream_stopping(raw) != 0
    }

    /// Runs `hook` once the host stops or closes the stream, or now if it has, for work that waits in
    /// something else (a child process to end, a socket to shut). It runs on the thread that serves the
    /// host, so it must return promptly. It is dropped unused when the work returns first.
    public func onStop(_ hook: @escaping @Sendable () -> Void) {
        condition.lock()
        let now = asked
        if !now, !over { hooks.append(hook) }
        condition.unlock()
        if now { hook() }
    }

    /// The engine knows that the work has returned; for tests.
    var isFinished: Bool {
        condition.lock()
        defer { condition.unlock() }
        return told
    }

    fileprivate func stop() {
        condition.lock()
        asked = true
        let due = hooks
        hooks = []
        condition.unlock()
        for hook in due { hook() }
    }

    // Tries until an answer, the timeout or the end of the work. The engine wakes a try as soon as there
    // is something; only the end of the work is looked for between tries.
    private func wait<T>(_ timeout: TimeInterval?, or late: EventStreamError,
                         _ attempt: (OpaquePointer, UInt32) throws -> T?) throws -> T {
        condition.lock()
        if over {
            condition.unlock()
            throw EventStreamError.closed
        }
        users += 1
        condition.unlock()
        defer {
            condition.lock()
            users -= 1
            condition.broadcast()
            condition.unlock()
        }
        let end = timeout.map { DispatchTime.now().uptimeNanoseconds + UInt64(max(0, min($0, 1e9)) * 1e9) }
        while true {
            var milliseconds = EventStream.slice
            var last = false
            if let end {
                let now = DispatchTime.now().uptimeNanoseconds
                let left = end > now ? (end - now + 999_999) / 1_000_000 : 0
                last = left <= UInt64(milliseconds)
                if last { milliseconds = UInt32(left) }
            }
            if let answer = try attempt(raw, milliseconds) { return answer }
            if last { throw late }
            condition.lock()
            let ended = over
            condition.unlock()
            if ended { throw EventStreamError.closed }
        }
    }

    /// The work has returned: lets every other thread out, then tells the engine.
    fileprivate func finish(_ error: RemoteError?) {
        defer {
            condition.lock()
            told = true
            condition.unlock()
        }
        condition.lock()
        over = true
        hooks = []
        while users > 0 { condition.wait() }
        condition.unlock()
        guard let error else {
            _ = ext_pledge_event_stream_finish(raw, nil, nil)
            return
        }
        // An error the wire would refuse must not spoil the read that carries it, nor lose its tail.
        let whole = !error.code.utf8.contains(0) && !error.message.utf8.contains(0)
        if !whole || ext_pledge_event_stream_finish(raw, error.code, error.message) == ext_pledge_status(EXT_PLEDGE_INVALID) {
            _ = ext_pledge_event_stream_finish(raw, EventStreams.failed.code, EventStreams.failed.message)
        }
    }
}

/// Event streams (`ext.stream/v2`, docs/adr-event-streams.md): work that outlives one call, whose items
/// are numbered and kept until the host acknowledges them, and that takes input and a stop from the host.
/// The rules are the engine's.
///
/// List `EventStreams.contract` in the descriptor's contracts and `EventStreams.signal` in its `reverse`,
/// and give `handle(_:)` the contract's calls. On a connection that carries frames (`JSONLine`) the guest
/// signals the host when a stream has something; elsewhere the host waits in the guest.
///
/// When the last reference goes the streams close, as `close(timeout:)` says, waiting up to five seconds.
public final class EventStreams: @unchecked Sendable {
    /// What a stream does, on a thread of its own, until it returns. A `RemoteError` it throws is what the
    /// host sees of a failure; of any other error the host sees only that the work failed. `stopped` and
    /// `closed`, which the stream's own methods throw, are no failure.
    public typealias Work = @Sendable (EventStream) throws -> Void

    public struct Options: Sendable {
        /// What the streams outlive.
        public enum Lifetime: String, Sendable { case session, process, durable }

        /// The streams open at once, 1 to 1024. A finished one counts until the host closes it.
        public var capacity = 16
        /// The items one stream keeps for the host; at the limit its work waits.
        public var maxItems = 1024
        /// The inputs one stream keeps for its work; beyond them the host is told `busy`.
        public var maxInputs = 64
        /// The bytes of the items, and of the inputs, one stream keeps; at least 1 MiB.
        public var maxBytes = 4 << 20
        public var lifetime = Lifetime.session
        /// The subject a call acts for, from what the host vouches for, at most 256 bytes; only the scope
        /// that opened a stream reaches it. Without one, every call is the one host's.
        public var scope: (@Sendable (Call) throws -> String)?
        public init() {}
    }

    /// For `Descriptor.contracts`.
    public static let contract = Contract(
        name: "ext.stream", version: "v2",
        operations: ["open", "read", "send", "stop", "close"].map { Operation(name: $0) })
    /// For `Descriptor.reverse`: how the guest tells the host that a stream has something.
    public static let signal = Contract(name: "ext.stream.signal", version: "v2", operations: [Operation(name: "ready")])

    fileprivate static let failed = RemoteError(code: "failed", message: "the stream's work failed")

    private let core: Core

    /// - Parameters:
    ///   - open: Starts a stream from its parameters (JSON text): checks them and returns its work. A
    ///     `RemoteError` it throws reaches the host.
    /// - Throws: `GuestError.engine` for a bound out of range.
    public init(options: Options = Options(), open: @escaping @Sendable (Call, Data) throws -> Work) throws {
        core = try Core(options, open)
    }

    deinit { close(timeout: 5) }

    /// Whether `handle(_:)` answers the call.
    public func serves(_ call: Call) -> Bool {
        call.contract == ContractRef(name: EventStreams.contract.name, version: EventStreams.contract.version)
    }

    /// Answers one call of `ext.stream/v2`.
    public func handle(_ call: Call) throws -> Data { try core.handle(call) }

    /// Closes every stream, which stops its work, and refuses new ones. Waits up to `timeout` seconds for
    /// the work to return; false when some still runs, which is then left to itself.
    @discardableResult
    public func close(timeout: TimeInterval) -> Bool { core.close(timeout: timeout) }

    /// One stream's work, which the engine holds until the stream is closed and the work has returned.
    private final class Job {
        let stream: EventStream
        init(_ stream: EventStream) { self.stream = stream }
    }

    /// The call behind an open, which the engine hands back to the callback.
    private final class Opening {
        let call: Call
        var error: Error?
        init(_ call: Call) { self.call = call }
    }

    /// What the engine's callbacks reach. Work that outlives the streams keeps it.
    private final class Core: @unchecked Sendable {
        private let open: @Sendable (Call, Data) throws -> Work
        private let scope: (@Sendable (Call) throws -> String)?
        private let condition = NSCondition()
        private var raw: OpaquePointer?
        private var calls = 0
        private var closing = false
        private var kept = false
        private weak var connection: Connection?  // the session that asked last is the one to signal

        init(_ options: Options, _ open: @escaping @Sendable (Call, Data) throws -> Work) throws {
            self.open = open
            scope = options.scope
            guard let capacity = UInt32(exactly: options.capacity), let items = UInt32(exactly: options.maxItems), items > 0,
                let inputs = UInt32(exactly: options.maxInputs), inputs > 0, options.maxBytes > 0
            else { throw GuestError.engine(ext_pledge_status(EXT_PLEDGE_INVALID)) }
            var created: OpaquePointer?
            let status = options.lifetime.rawValue.withCString { lifetime in
                var o = ext_pledge_event_stream_options()
                o.struct_size = UInt32(MemoryLayout<ext_pledge_event_stream_options>.size)
                o.capacity = capacity
                o.max_items = items
                o.max_inputs = inputs
                o.max_bytes = options.maxBytes
                o.lifetime = lifetime
                o.user = Unmanaged.passUnretained(self).toOpaque()
                o.open = { user, options, parameters, length, stream, work in
                    let opening = Unmanaged<Opening>.fromOpaque(options!.pointee.value).takeUnretainedValue()
                    let core = Unmanaged<Core>.fromOpaque(user!).takeUnretainedValue()
                    do {
                        work!.pointee = try core.start(opening.call, Data(bytes: parameters!, count: length), stream!)
                        return ext_pledge_status(EXT_PLEDGE_OK)
                    } catch {
                        opening.error = error
                        return ext_pledge_status(EXT_PLEDGE_IO)
                    }
                }
                o.stop = { _, work in Unmanaged<Job>.fromOpaque(work!).takeUnretainedValue().stream.stop() }
                o.release = { _, work in Unmanaged<Job>.fromOpaque(work!).release() }
                o.ready = { user, id in Unmanaged<Core>.fromOpaque(user!).takeUnretainedValue().ready(String(cString: id!)) }
                return ext_pledge_event_streams_create(&o, &created)
            }
            guard status == ext_pledge_status(EXT_PLEDGE_OK), let created else { throw GuestError.engine(status) }
            raw = created
        }

        private func start(_ call: Call, _ parameters: Data, _ stream: OpaquePointer) throws -> UnsafeMutableRawPointer {
            let work = try open(call, parameters)
            let job = Job(EventStream(stream))
            let thread = Thread { [self, stream = job.stream] in
                // The engine may let go of the job, and `close` return, as soon as the stream has finished.
                withExtendedLifetime(self) {
                    do {
                        try autoreleasepool { try work(stream) }
                        stream.finish(nil)
                    } catch EventStreamError.closed, EventStreamError.stopped {
                        stream.finish(nil)
                    } catch let error as RemoteError {
                        stream.finish(error)
                    } catch {
                        stream.finish(EventStreams.failed)
                    }
                }
            }
            thread.name = "ext-event-stream"
            thread.start()
            return Unmanaged.passRetained(job).toOpaque()
        }

        // A hint: when it is lost the host asks on its timer.
        private func ready(_ id: String) {
            condition.lock()
            let connection = connection
            condition.unlock()
            let signal = EventStreams.signal
            try? connection?.signal(ContractRef(name: signal.name, version: signal.version), "ready", payload: Data("{\"id\":\"\(id)\"}".utf8))
        }

        func handle(_ call: Call) throws -> Data {
            let subject = Array(try scope.map { try $0(call) }?.utf8 ?? "host".utf8)
            condition.lock()
            guard !closing, let raw else {
                condition.unlock()
                throw Core.refusal(ext_pledge_status(EXT_PLEDGE_CLOSED))
            }
            calls += 1
            if let connection = call.channel?.connection { self.connection = connection }
            condition.unlock()
            defer {
                condition.lock()
                calls -= 1
                condition.broadcast()
                condition.unlock()
            }
            let opening = Opening(call)
            var out = ext_pledge_buffer(data: nil, len: 0)
            defer { ext_pledge_buffer_free(&out) }
            let status = withExtendedLifetime(opening) {
                var options = ext_pledge_call_options(
                    struct_size: UInt32(MemoryLayout<ext_pledge_call_options>.size),
                    timeout_ms: min(max(1, call.remainingMilliseconds), 30_000), cancel: nil,
                    value: Unmanaged.passUnretained(opening).toOpaque())
                return call.payload.withUnsafeBytes { payload in
                    ext_pledge_event_streams_call(
                        raw, subject, subject.count, call.operation, payload.bindMemory(to: UInt8.self).baseAddress, payload.count,
                        &options, &out)
                }
            }
            if let error = opening.error { throw error }
            guard status == ext_pledge_status(EXT_PLEDGE_OK), let data = out.data else { throw Core.refusal(status) }
            return Data(bytes: data, count: out.len)
        }

        private static func refusal(_ status: ext_pledge_status) -> Error {
            if status == ext_pledge_status(EXT_PLEDGE_CLOSED) { return RemoteError(code: "closed", message: "the guest is closing") }
            guard let code = ext_pledge_event_stream_error(status) else { return GuestError.engine(status) }
            let message: String
            switch status {
            case ext_pledge_status(EXT_PLEDGE_DENIED): message = "stream access denied"
            case ext_pledge_status(EXT_PLEDGE_NOT_FOUND): message = "no such stream"
            case ext_pledge_status(EXT_PLEDGE_SEQUENCE): message = "the position is forgotten, or the work has ended"
            case ext_pledge_status(EXT_PLEDGE_CAPACITY): message = "too many streams are open, or the stream's input is full"
            default: message = "invalid stream request"
            }
            return RemoteError(code: String(cString: code), message: message)
        }

        func close(timeout: TimeInterval) -> Bool {
            condition.lock()
            defer { condition.unlock() }
            guard let raw else { return true }
            closing = true
            condition.unlock()
            _ = ext_pledge_event_streams_close(raw)  // runs the stop hooks
            let end = Date(timeIntervalSinceNow: max(0, timeout))
            condition.lock()
            while let raw = self.raw {
                if calls == 0, ext_pledge_event_streams_destroy(raw) == ext_pledge_status(EXT_PLEDGE_OK) {
                    self.raw = nil
                    if kept { Unmanaged.passUnretained(self).release() }
                    break
                }
                if Date() >= end {
                    // The engine still calls back here when that work ends.
                    if !kept { _ = Unmanaged.passRetained(self) }
                    kept = true
                    return false
                }
                _ = condition.wait(until: Date(timeIntervalSinceNow: 0.002))
            }
            return true
        }
    }
}
