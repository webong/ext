import CExtLedger
import Darwin
import ExtGuest
import ExtPeer
import Foundation

/// Durable `ext.peer.binding` ledger usable in both host apps and extensions
/// (for example inside an iOS App Group container). On iOS, mutating calls are
/// wrapped in `ProcessInfo.performExpiringActivity` so the OS does not suspend
/// the process while `lib/ledger` briefly holds its `flock` (`0xdead10cc`).
public final class AppGroupLedger: @unchecked Sendable {
    public static let namespace = "ext.peer.binding"
    public static let vertexKind = "ext.peer.binding/binding"

    private let lock = NSLock()
    private var handle: UInt64
    private var registered = false

    public init(path: String) throws {
        guard path.hasPrefix("/"), !path.utf8.contains(0) else { throw MobilePeerError.invalid }
        let config = try JSONSerialization.data(withJSONObject: [
            "object": "store",
            "backend": "file",
            "path": path,
        ])
        var opened: UInt64 = 0
        let status = config.withUnsafeBytes { raw in
            ext_ledger_open(raw.bindMemory(to: CChar.self).baseAddress, raw.count, &opened)
        }
        guard status == Int32(EXT_LEDGER_OK.rawValue) else { throw MobilePeerError.io }
        self.handle = opened
    }

    deinit {
        close()
    }

    public func close() {
        lock.lock()
        let current = handle
        handle = 0
        lock.unlock()
        if current != 0 {
            ext_ledger_close(current)
        }
    }

    public func save(id: String, bindingJSON: Data) throws {
        guard !id.isEmpty, id.utf8.count <= 256 else { throw MobilePeerError.invalid }
        let validated = try MobilePeerServices.validateBinding(bindingJSON)
        try withWriteGuard {
            guard let obj = try JSONSerialization.jsonObject(with: validated) as? [String: Any] else {
                throw MobilePeerError.invalid
            }
            try self.registerSchemaIfNeeded()
            // Replace cleanly if already present: check existence first.
            let exists = (try? self.getVertexRaw(id: id)) != nil
            var tx: [String: Any] = [
                "namespace": Self.namespace,
                "vertices": [[
                    "id": id,
                    "kind": Self.vertexKind,
                    "attributes": ["binding": obj],
                ]],
            ]
            if exists {
                tx["delete_vertices"] = [["id": id]]
            }
            _ = try self.call("apply", input: ["transaction": tx])
        }
    }

    public func remove(id: String) throws {
        guard !id.isEmpty else { throw MobilePeerError.invalid }
        try withWriteGuard {
            try self.registerSchemaIfNeeded()
            let tx: [String: Any] = [
                "namespace": Self.namespace,
                "delete_vertices": [["id": id]],
            ]
            do {
                _ = try self.call("apply", input: ["transaction": tx])
            } catch MobilePeerError.notFound {
                return
            }
        }
    }

    public func listBindings() throws -> [Data] {
        try ensureRegistered()
        let raw = try call("query_vertices", input: [
            "query": ["namespace": Self.namespace, "limit": 64],
        ])
        guard let rows = try JSONSerialization.jsonObject(with: raw) as? [[String: Any]] else {
            throw MobilePeerError.invalid
        }
        var results: [Data] = []
        for row in rows {
            if let attrs = row["attributes"] as? [String: Any],
               let binding = attrs["binding"] {
                results.append(try JSONSerialization.data(withJSONObject: binding, options: []))
            }
        }
        return results
    }

    private func getVertexRaw(id: String) throws -> Data {
        try call("get_vertex", input: ["namespace": Self.namespace, "id": id])
    }

    private func registerSchemaIfNeeded() throws {
        let already = lock.withLock { registered }
        if already { return }
        let schema: [String: Any] = [
            "namespace": Self.namespace,
            "version": "1",
            "kinds": [Self.vertexKind],
        ]
        _ = try call("register", input: ["schema": schema])
        lock.withLock { registered = true }
    }

    private func ensureRegistered() throws {
        try withWriteGuard {
            try self.registerSchemaIfNeeded()
        }
    }

    private func withWriteGuard(_ body: @escaping () throws -> Void) throws {
        #if os(iOS)
        let stateLock = NSLock()
        var started = false
        var capturedError: Error?
        let done = DispatchSemaphore(value: 0)
        ProcessInfo.processInfo.performExpiringActivity(withReason: "io.ext.peer.ledger.write") { expired in
            if expired {
                let shouldSignal: Bool = stateLock.withLock {
                    if started { return false }
                    capturedError = MobilePeerError.timeout
                    return true
                }
                if shouldSignal { done.signal() }
                return
            }
            stateLock.withLock { started = true }
            do {
                try body()
            } catch {
                stateLock.withLock { capturedError = error }
            }
            done.signal()
        }
        done.wait()
        if let error = stateLock.withLock({ capturedError }) {
            throw error
        }
        #else
        try body()
        #endif
    }

    private func call(_ operation: String, input: [String: Any]) throws -> Data {
        let current = lock.withLock { handle }
        guard current != 0 else { throw MobilePeerError.closed }
        let encoded = try JSONSerialization.data(withJSONObject: input, options: [])
        var out: UnsafeMutablePointer<CChar>?
        var size = 0
        let status = encoded.withUnsafeBytes { raw in
            ext_ledger_call(current, operation, raw.bindMemory(to: CChar.self).baseAddress, raw.count, &out, &size)
        }
        defer { ext_ledger_free(out) }
        if status == Int32(EXT_LEDGER_NOT_FOUND.rawValue) {
            throw MobilePeerError.notFound
        }
        guard status == Int32(EXT_LEDGER_OK.rawValue) else {
            throw MobilePeerError.io
        }
        guard let out else { return Data("null".utf8) }
        return Data(bytes: out, count: size)
    }
}

/// Compact POSIX Unix-domain-socket peer server suitable for same-team iOS App
/// Groups (including extensions such as ReplayKit Broadcast Upload Extensions)
/// and macOS local testing. Strictly enforces Darwin's `< 104`-byte `sun_path`
/// ceiling, `0700` directory mode, `SO_NOSIGPIPE`, and `getpeereid == geteuid()`.
public final class AppGroupSocketServer: @unchecked Sendable {
    public static let darwinMaxSunPath = 104
    static let maxFrameBytes = 24 * 1024 * 1024

    public let socketPath: String
    private let dirPath: String
    private let service: PeerService
    private let authorize: @Sendable () throws -> Void
    private let lock = NSLock()
    private var listenFD: Int32 = -1
    private var closed = false
    private let queue = DispatchQueue(label: "io.ext.peer.appgroup.server", attributes: .concurrent)

    public init(
        baseDirectory: String,
        service: PeerService,
        authorize: @escaping @Sendable () throws -> Void = {}
    ) throws {
        guard baseDirectory.hasPrefix("/"), !baseDirectory.utf8.contains(0) else {
            throw MobilePeerError.invalid
        }
        var trimmed = baseDirectory
        while trimmed.count > 1 && trimmed.hasSuffix("/") {
            trimmed.removeLast()
        }
        let suffix = MobilePeerEncoding.randomBytes(4).map { String(format: "%02x", $0) }.joined()
        let dir = "\(trimmed)/\(suffix)"
        let path = "\(dir)/s"
        guard path.utf8.count < Self.darwinMaxSunPath else {
            throw MobilePeerError.invalid
        }
        try FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
        guard chmod(dir, 0o700) == 0 else {
            try? FileManager.default.removeItem(atPath: dir)
            throw MobilePeerError.io
        }
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else {
            try? FileManager.default.removeItem(atPath: dir)
            throw MobilePeerError.io
        }
        var one: Int32 = 1
        _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        guard bindUnixSocket(fd: fd, path: path), listen(fd, 16) == 0 else {
            Darwin.close(fd)
            try? FileManager.default.removeItem(atPath: dir)
            throw MobilePeerError.io
        }
        self.dirPath = dir
        self.socketPath = path
        self.service = service
        self.authorize = authorize
        self.listenFD = fd
    }

    deinit {
        stop()
    }

    public func start() {
        queue.async { [weak self] in
            guard let self else { return }
            self.acceptLoop()
        }
    }

    public func stop() {
        let fd: Int32 = lock.withLock {
            if closed { return -1 }
            closed = true
            let current = listenFD
            listenFD = -1
            return current
        }
        if fd >= 0 {
            Darwin.shutdown(fd, SHUT_RDWR)
            Darwin.close(fd)
        }
        unlink(socketPath)
        rmdir(dirPath)
    }

    private func acceptLoop() {
        while true {
            let fd = lock.withLock { closed ? -1 : listenFD }
            guard fd >= 0 else { return }
            let client = accept(fd, nil, nil)
            if client < 0 {
                if errno == EINTR { continue }
                return
            }
            var one: Int32 = 1
            _ = setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
            if !verifySameUser(client) {
                Darwin.close(client)
                continue
            }
            queue.async { [weak self] in
                guard let self else {
                    Darwin.close(client)
                    return
                }
                self.handleConnection(client)
            }
        }
    }

    private func handleConnection(_ fd: Int32) {
        defer { Darwin.close(fd) }
        do {
            try authorize()
            let requestData = try readFrame(fd: fd)
            guard let obj = try JSONSerialization.jsonObject(with: requestData) as? [String: Any],
                  let op = obj["op"] as? String else {
                try writeFrame(fd: fd, data: errorReply("invalid"))
                return
            }
            if op == "descriptor" {
                let desc = try service.descriptorJSON()
                try writeFrame(fd: fd, data: desc)
            } else if op == "call", let reqObj = obj["request"] {
                let reqData = try JSONSerialization.data(withJSONObject: reqObj, options: [])
                let sem = DispatchSemaphore(value: 0)
                var resultData: Data?
                var resultError: Error?
                Task {
                    do {
                        resultData = try await self.service.invoke(reqData)
                    } catch {
                        resultError = error
                    }
                    sem.signal()
                }
                sem.wait()
                if let resultData {
                    try writeFrame(fd: fd, data: resultData)
                } else {
                    _ = resultError
                    try writeFrame(fd: fd, data: errorReply("denied"))
                }
            } else {
                try writeFrame(fd: fd, data: errorReply("invalid"))
            }
        } catch {
            try? writeFrame(fd: fd, data: errorReply("io"))
        }
    }
}

/// Client for `AppGroupSocketServer`.
public enum AppGroupSocketClient {
    /// How long an exchange may wait on a peer by default. A provider that iOS
    /// suspended while it still listens accepts nothing, and without a bound the
    /// caller would wait for it forever.
    public static let defaultTimeout: TimeInterval = 10

    /// The sockets `AppGroupSocketServer` instances listen on under `baseDirectory`
    /// (each server binds `<baseDirectory>/<8 hex>/s`), newest first. A listed
    /// socket may belong to a server that has since been suspended or killed:
    /// connecting tells, and a caller tries the next one.
    public static func sockets(in baseDirectory: String) -> [String] {
        guard let entries = try? FileManager.default.contentsOfDirectory(atPath: baseDirectory) else { return [] }
        var found: [(path: String, modified: Date)] = []
        for entry in entries where entry.utf8.count == 8 && entry.allSatisfy(\.isHexDigit) {
            let path = "\(baseDirectory)/\(entry)/s"
            var info = stat()
            guard lstat(path, &info) == 0, (info.st_mode & S_IFMT) == S_IFSOCK else { continue }
            let modified = Date(timeIntervalSince1970: TimeInterval(info.st_mtimespec.tv_sec))
            found.append((path, modified))
        }
        return found.sorted { $0.modified > $1.modified }.map(\.path)
    }

    public static func descriptor(socketPath: String, timeout: TimeInterval = defaultTimeout) throws -> Data {
        let req = try JSONSerialization.data(withJSONObject: ["op": "descriptor"], options: [])
        return try exchange(socketPath: socketPath, payload: req, timeout: timeout)
    }

    public static func call(socketPath: String, request: Data, timeout: TimeInterval = defaultTimeout) throws -> Data {
        let reqObj = try JSONSerialization.jsonObject(with: request)
        let envelope = try JSONSerialization.data(withJSONObject: ["op": "call", "request": reqObj], options: [])
        return try exchange(socketPath: socketPath, payload: envelope, timeout: timeout)
    }

    private static func exchange(socketPath: String, payload: Data, timeout: TimeInterval) throws -> Data {
        guard socketPath.hasPrefix("/"), socketPath.utf8.count < AppGroupSocketServer.darwinMaxSunPath,
              timeout > 0 else {
            throw MobilePeerError.invalid
        }
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { throw MobilePeerError.io }
        defer { Darwin.close(fd) }
        var one: Int32 = 1
        _ = setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
        var bound = timeval(tv_sec: Int(timeout), tv_usec: Int32((timeout - timeout.rounded(.down)) * 1_000_000))
        _ = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &bound, socklen_t(MemoryLayout<timeval>.size))
        _ = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &bound, socklen_t(MemoryLayout<timeval>.size))
        guard connectUnixSocket(fd: fd, path: socketPath) else {
            throw MobilePeerError.io
        }
        guard verifySameUser(fd) else {
            throw MobilePeerError.denied
        }
        try writeFrame(fd: fd, data: payload)
        return try readFrame(fd: fd)
    }
}

private func verifySameUser(_ fd: Int32) -> Bool {
    var uid: uid_t = 0
    var gid: gid_t = 0
    guard getpeereid(fd, &uid, &gid) == 0 else { return false }
    return uid == geteuid()
}

private func bindUnixSocket(fd: Int32, path: String) -> Bool {
    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    let bytes = Array(path.utf8CString)
    guard bytes.count <= MemoryLayout.size(ofValue: addr.sun_path) else { return false }
    withUnsafeMutableBytes(of: &addr.sun_path) { raw in
        for i in 0..<bytes.count {
            raw[i] = UInt8(bitPattern: bytes[i])
        }
    }
    let len = socklen_t(MemoryLayout<sockaddr_un>.size)
    return withUnsafePointer(to: &addr) { ptr in
        ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sockPtr in
            Darwin.bind(fd, sockPtr, len) == 0
        }
    }
}

private func connectUnixSocket(fd: Int32, path: String) -> Bool {
    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    let bytes = Array(path.utf8CString)
    guard bytes.count <= MemoryLayout.size(ofValue: addr.sun_path) else { return false }
    withUnsafeMutableBytes(of: &addr.sun_path) { raw in
        for i in 0..<bytes.count {
            raw[i] = UInt8(bitPattern: bytes[i])
        }
    }
    let len = socklen_t(MemoryLayout<sockaddr_un>.size)
    return withUnsafePointer(to: &addr) { ptr in
        ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sockPtr in
            Darwin.connect(fd, sockPtr, len) == 0
        }
    }
}

private func writeExact(fd: Int32, data: Data) throws {
    try data.withUnsafeBytes { raw in
        var written = 0
        let total = raw.count
        guard let base = raw.baseAddress else { return }
        while written < total {
            let n = Darwin.write(fd, base.advanced(by: written), total - written)
            if n < 0 {
                if errno == EINTR { continue }
                // SO_SNDTIMEO ran out.
                if errno == EAGAIN || errno == EWOULDBLOCK { throw MobilePeerError.timeout }
                throw MobilePeerError.io
            }
            if n == 0 { throw MobilePeerError.closed }
            written += n
        }
    }
}

private func readExact(fd: Int32, count: Int) throws -> Data {
    var buf = [UInt8](repeating: 0, count: count)
    var offset = 0
    while offset < count {
        let n = buf.withUnsafeMutableBytes { raw in
            Darwin.read(fd, raw.baseAddress!.advanced(by: offset), count - offset)
        }
        if n < 0 {
            if errno == EINTR { continue }
            // SO_RCVTIMEO ran out.
            if errno == EAGAIN || errno == EWOULDBLOCK { throw MobilePeerError.timeout }
            throw MobilePeerError.io
        }
        if n == 0 { throw MobilePeerError.closed }
        offset += n
    }
    return Data(buf)
}

private func writeFrame(fd: Int32, data: Data) throws {
    guard data.count <= AppGroupSocketServer.maxFrameBytes else { throw MobilePeerError.invalid }
    try writeExact(fd: fd, data: MobilePeerEncoding.uint32BE(UInt32(data.count)))
    try writeExact(fd: fd, data: data)
}

private func readFrame(fd: Int32) throws -> Data {
    let header = try readExact(fd: fd, count: 4)
    let len = Int(MobilePeerEncoding.readUInt32BE(header))
    guard len > 0, len <= AppGroupSocketServer.maxFrameBytes else { throw MobilePeerError.invalid }
    return try readExact(fd: fd, count: len)
}

private func errorReply(_ code: String) -> Data {
    Data(#"{"error":{"code":"\#(code)","message":"peer error"}}"#.utf8)
}
