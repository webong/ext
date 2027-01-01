import CryptoKit
import ExtGuest
import ExtTerminal
import Foundation

// Serves ext.system.terminal/v1 (tests/fixtures/system/terminal/v1): every stream of ext.stream/v2 is a
// program in a terminal.

private let chunk = 65536
private let grace = 2.0  // seconds between a hangup and the end of what ignores it
private let contract = Contract(name: "ext.system.terminal", version: "v1", operations: [Operation(name: "describe", surface: "observation")])

private func invalid(_ message: String = "the parameters are not valid") -> RemoteError { RemoteError(code: "invalid", message: message) }

/// The object in JSON text, which has no field but those named.
private func object(_ value: Any?, only names: Set<String>) throws -> [String: Any] {
    guard let object = value as? [String: Any], names.isSuperset(of: object.keys) else { throw invalid() }
    return object
}
private func text(_ value: Any?, _ sizes: ClosedRange<Int>) throws -> String {
    guard let text = value as? String, sizes.contains(text.utf8.count), !text.utf8.contains(0) else { throw invalid() }
    return text
}
private func size(_ value: Any?) throws -> Terminal.Size {
    func side(_ value: Any?) throws -> UInt16 {
        guard let number = value as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID(), let side = UInt16(exactly: number), 1...1000 ~= side
        else { throw invalid() }
        return side
    }
    let size = try object(value, only: ["columns", "rows"])
    return Terminal.Size(columns: try side(size["columns"]), rows: try side(size["rows"]))
}
private func json(_ data: Data) -> Any? { try? JSONSerialization.jsonObject(with: data, options: .fragmentsAllowed) }

private func open(_ parameters: Data) throws -> Terminal {
    let p = try object(json(parameters), only: ["argv", "environment", "directory", "size", "sandbox"])
    guard let argv = p["argv"] as? [Any], 1...257 ~= argv.count else { throw invalid() }
    let words = try argv.map { try text($0, 0...4096) }
    guard words[0].hasPrefix("/") else { throw invalid("the program is named by its absolute path") }
    var launch = Terminal.Launch(executable: words[0], arguments: Array(words.dropFirst()))
    if let environment = p["environment"] {
        guard let entries = environment as? [Any], entries.count <= 255 else { throw invalid() }
        launch.environment = try entries.map {
            let entry = try text($0, 2...8192)
            guard let equals = entry.firstIndex(of: "="), equals > entry.startIndex else { throw invalid() }
            return entry
        }
    }
    if !launch.environment.contains(where: { $0.hasPrefix("TERM=") }) { launch.environment.append("TERM=xterm-256color") }
    if let directory = p["directory"] { launch.directory = try text(directory, 1...4096) }
    if let sandbox = p["sandbox"] {
        launch.sandbox = try object(sandbox, only: ["grant", "accept", "driver", "secrets"])
        guard launch.sandbox?["grant"] is [String: Any] else { throw invalid() }
    }
    let wanted = try size(p["size"])
    guard access(words[0], F_OK) == 0 else { throw RemoteError(code: "not_found", message: "there is no such program") }
    do {
        return try Terminal(launch, size: wanted)
    } catch Terminal.Failure.invalid {
        throw invalid("the program cannot be started so")
    } catch Terminal.Failure.denied {
        throw RemoteError(code: "denied", message: "the grant does not let the program run")
    } catch Terminal.Failure.unsupported {
        throw RemoteError(code: "unsupported", message: "this machine does not enforce what the grant asks")
    } catch {
        throw RemoteError(code: "io", message: "the program did not start")
    }
}

/// One session: this thread reads the terminal, another what the host sends.
private final class Session: @unchecked Sendable {
    private let terminal: Terminal
    private let stream: EventStream
    private let lock = NSLock()
    private var over = false, bad = false

    init(_ terminal: Terminal, _ stream: EventStream) {
        self.terminal = terminal
        self.stream = stream
    }

    private func locked<T>(_ work: () -> T) -> T {
        lock.lock()
        defer { lock.unlock() }
        return work()
    }
    private func emit(_ item: [String: Any]) throws { try stream.write(json: JSONSerialization.data(withJSONObject: item)) }

    private func take(_ input: Data) throws {
        let input = try object(json(input), only: ["write", "resize"])
        guard input.count == 1 else { throw invalid() }
        if let wanted = input["resize"] {
            terminal.resize(try size(wanted))
            return
        }
        guard let typed = (input["write"] as? String).flatMap({ Data(base64Encoded: $0) }), typed.count <= chunk else { throw invalid() }
        var left = typed
        while !left.isEmpty, !locked({ over }) {  // a program that does not read keeps what is typed waiting
            guard let n = terminal.write(left, timeout: 0.1) else { return }
            left = Data(left.dropFirst(n))
        }
    }
    private func takeInput() {
        while !locked({ over }) {
            do {
                try take(stream.input(timeout: 0.25))
            } catch EventStreamError.empty {
                continue
            } catch {
                if error is RemoteError { locked { bad = true } }
                return
            }
        }
    }

    func run() throws {
        let input = DispatchGroup()
        defer { terminal.end() }
        try emit(["started": ["pid": Int(terminal.processID), "boundary": JSONSerialization.jsonObject(with: terminal.boundary)]])
        input.enter()
        Thread.detachNewThread { [self] in
            takeInput()
            input.leave()
        }
        defer {
            locked { over = true }
            input.wait()
        }
        var code: Int32?
        var deadline: Date?
        while !locked({ bad }) {
            code = terminal.exitCode
            if code != nil { break }
            if deadline == nil, stream.isStopping {
                terminal.hangUp()
                deadline = Date(timeIntervalSinceNow: grace)
            }
            if let deadline, Date() > deadline { break }
            if let data = terminal.read(timeout: deadline == nil ? 0.1 : 0.02) {
                if !data.isEmpty { try emit(["output": data.base64EncodedString()]) }
            } else {
                usleep(2000)  // the exit is known in a moment
            }
        }
        terminal.end()
        while let data = terminal.read(timeout: 0), !data.isEmpty { try emit(["output": data.base64EncodedString()]) }
        try emit(["exit": code.map { ["code": Int($0)] } ?? [:]])
        if locked({ bad }) { throw invalid("the input is not one") }
    }
}

guard [[], ["run"]].contains(Array(CommandLine.arguments.dropFirst())) else { exit(2) }
do {
    let binary = URL(fileURLWithPath: CommandLine.arguments[0])
    let revision = SHA256.hash(data: try Data(contentsOf: binary)).map { String(format: "%02x", $0) }.joined()
    var options = EventStreams.Options()
    options.capacity = 64
    let streams = try EventStreams(options: options) { _, parameters in
        let terminal = try open(parameters)
        return { stream in try Session(terminal, stream).run() }
    }
    var descriptor = Descriptor(
        identity: Identity(id: "system.terminal.darwin", revision: revision, version: "1.0.0"),
        contracts: [contract, EventStreams.contract])
    descriptor.reverse = [EventStreams.signal]
    let guest = try Guest(descriptor: descriptor) { call in
        try call.checkDeadline()
        if streams.serves(call) { return try streams.handle(call) }
        guard let request = json(call.payload) as? [String: Any], request.isEmpty else { throw invalid("describe takes nothing") }
        return try JSONSerialization.data(withJSONObject: ["driver": "pty", "confines": Terminal.canConfine] as [String: Any])
    }
    let served = Result { try JSONLine.serveStandardIO(guest) }
    streams.close(timeout: 5)  // every program ends with the guest
    try served.get()
    exit(0)
} catch {
    FileHandle.standardError.write(Data("terminal guest: \(error)\n".utf8))
    exit(1)
}
