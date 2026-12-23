import Foundation
#if canImport(CryptoKit)
import CryptoKit
#endif
#if canImport(os)
import os
#endif
#if os(macOS)
import Security
#endif

/// Result categories matching the `ext.privilege` ledger outcome contract.
public enum PrivilegeResultCode: String, Sendable, Equatable, Codable {
    case ok
    case failed
    case declined
    case denied
    case timeout
    case canceled
    case unsupported
    case error
}

/// Request to execute one sealed package artifact with macOS OS elevation.
/// The caller owns package trust, per-digest grant verification, and writing
/// the `ext.privilege` ledger intent before calling `elevate(_:)`.
public struct PrivilegeRequest: Sendable, Equatable {
    public var callID: String
    public var packageID: String
    public var operation: String
    public var packageDigest: String
    public var executablePath: String
    public var expectedArtifactSHA256: String
    public var arguments: [String]
    public var timeoutSeconds: TimeInterval
    public var user: String
    public var product: String

    public init(
        callID: String,
        packageID: String,
        operation: String,
        packageDigest: String,
        executablePath: String,
        expectedArtifactSHA256: String,
        arguments: [String] = [],
        timeoutSeconds: TimeInterval = 300,
        user: String = NSUserName(),
        product: String = "ext"
    ) {
        self.callID = callID
        self.packageID = packageID
        self.operation = operation
        self.packageDigest = packageDigest
        self.executablePath = executablePath
        self.expectedArtifactSHA256 = expectedArtifactSHA256
        self.arguments = arguments
        self.timeoutSeconds = timeoutSeconds
        self.user = user
        self.product = product
    }
}

public struct PrivilegeOutcome: Sendable, Equatable {
    public var resultCode: PrivilegeResultCode
    public var exitStatus: Int32
    public var durationMs: Int64
    public var output: Data
    public var error: String?

    public init(
        resultCode: PrivilegeResultCode,
        exitStatus: Int32 = -1,
        durationMs: Int64 = 0,
        output: Data = Data(),
        error: String? = nil
    ) {
        self.resultCode = resultCode
        self.exitStatus = exitStatus
        self.durationMs = durationMs
        self.output = output
        self.error = error
    }
}

/// Abstracts the OS authorization mechanism so tests can exercise validation,
/// digest verification, OS logging, and declined-prompt handling without
/// spawning an interactive macOS password sheet.
public protocol AuthorizationExecutor: Sendable {
    func execute(executablePath: String, arguments: [String], timeoutSeconds: TimeInterval) -> PrivilegeOutcome
}

public enum PrivilegeValidation {
    private static let unprivilegedOnly: Set<String> = ["inventory", "observe", "list", "programs"]

    public static func isHex64(_ value: String) -> Bool {
        guard value.utf8.count == 64 else { return false }
        for b in value.utf8 {
            let isDigit = (b >= 48 && b <= 57)
            let isLowerHex = (b >= 97 && b <= 102)
            if !isDigit && !isLowerHex { return false }
        }
        return true
    }

    public static func validate(_ req: PrivilegeRequest) -> String? {
        if req.callID.isEmpty || req.packageID.isEmpty || req.operation.isEmpty {
            return "callID, packageID, and operation are required"
        }
        if unprivilegedOnly.contains(req.operation) {
            return "operation \"\(req.operation)\" may not run elevated"
        }
        if !isHex64(req.packageDigest) || !isHex64(req.expectedArtifactSHA256) {
            return "packageDigest and expectedArtifactSHA256 must be 64-char lowercase hex SHA-256"
        }
        if !req.executablePath.hasPrefix("/") {
            return "executablePath must be absolute"
        }
        if req.timeoutSeconds <= 0 {
            return "timeoutSeconds must be positive"
        }
        return nil
    }

    public static func sha256File(at path: String) throws -> String {
        let data = try Data(contentsOf: URL(fileURLWithPath: path), options: .mappedIfSafe)
        #if canImport(CryptoKit)
        let digest = SHA256.hash(data: data)
        return digest.map { String(format: "%02x", $0) }.joined()
        #else
        throw NSError(domain: "ExtPrivilege", code: 1, userInfo: [NSLocalizedDescriptionKey: "CryptoKit unavailable"])
        #endif
    }
}

#if os(macOS)
/// macOS Authorization Services executor (`Security.framework`).
/// Prompts the user through the OS dialog on every call and destroys rights
/// immediately after (`kAuthorizationFlagDestroyRights`). Never reads a password
/// and never caches credentials.
public struct MacOSAuthorizationServicesExecutor: AuthorizationExecutor {
    public init() {}

    public func execute(executablePath: String, arguments: [String], timeoutSeconds: TimeInterval) -> PrivilegeOutcome {
        let start = Date()
        var authRef: AuthorizationRef?
        var status = AuthorizationCreate(nil, nil, [], &authRef)
        guard status == errAuthorizationSuccess, let auth = authRef else {
            return PrivilegeOutcome(
                resultCode: status == errAuthorizationCanceled ? .declined : .denied,
                exitStatus: -1,
                durationMs: elapsedMs(since: start),
                error: "AuthorizationCreate failed: \(status)"
            )
        }
        defer {
            AuthorizationFree(auth, [.destroyRights])
        }

        // Request the execute right explicitly with user interaction required.
        let rightName = kAuthorizationRightExecute
        let flags: AuthorizationFlags = [.interactionAllowed, .extendRights, .preAuthorize]
        status = rightName.withCString { namePtr in
            executablePath.withCString { pathPtr in
                var item = AuthorizationItem(
                    name: namePtr,
                    valueLength: strlen(pathPtr),
                    value: UnsafeMutableRawPointer(mutating: pathPtr),
                    flags: 0
                )
                return withUnsafeMutablePointer(to: &item) { itemPtr in
                    var rights = AuthorizationRights(count: 1, items: itemPtr)
                    return AuthorizationCopyRights(auth, &rights, nil, flags, nil)
                }
            }
        }
        if status == errAuthorizationCanceled {
            return PrivilegeOutcome(
                resultCode: .declined,
                exitStatus: -1,
                durationMs: elapsedMs(since: start),
                error: "OS authorization prompt declined"
            )
        }
        if status != errAuthorizationSuccess {
            return PrivilegeOutcome(
                resultCode: .denied,
                exitStatus: -1,
                durationMs: elapsedMs(since: start),
                error: "AuthorizationCopyRights failed: \(status)"
            )
        }

        // Execute the verified artifact with narrow arguments and capture its pipe output.
        var cArgs: [UnsafeMutablePointer<CChar>?] = arguments.map { strdup($0) }
        cArgs.append(nil)
        defer {
            for ptr in cArgs where ptr != nil { free(ptr) }
        }
        var pipe: UnsafeMutablePointer<FILE>?
        status = executablePath.withCString { pathPtr in
            cArgs.withUnsafeMutableBufferPointer { buf in
                // AuthorizationExecuteWithPrivileges is the Security.framework API for
                // one-shot OS-prompted elevation without a persistent privileged helper.
                typealias ExecFn = @convention(c) (
                    AuthorizationRef,
                    UnsafePointer<CChar>,
                    AuthorizationFlags,
                    UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>,
                    UnsafeMutablePointer<UnsafeMutablePointer<FILE>?>?
                ) -> OSStatus
                guard let sym = dlsym(UnsafeMutableRawPointer(bitPattern: -2), "AuthorizationExecuteWithPrivileges") else {
                    return errAuthorizationDenied
                }
                let fn = unsafeBitCast(sym, to: ExecFn.self)
                return fn(auth, pathPtr, [], buf.baseAddress!, &pipe)
            }
        }
        if status == errAuthorizationCanceled {
            return PrivilegeOutcome(
                resultCode: .declined,
                exitStatus: -1,
                durationMs: elapsedMs(since: start),
                error: "OS authorization prompt declined"
            )
        }
        if status != errAuthorizationSuccess {
            return PrivilegeOutcome(
                resultCode: .failed,
                exitStatus: -1,
                durationMs: elapsedMs(since: start),
                error: "AuthorizationExecuteWithPrivileges failed: \(status)"
            )
        }

        var output = Data()
        let maxBytes = 4 * 1024 * 1024
        if let pipe = pipe {
            defer { fclose(pipe) }
            let fd = fileno(pipe)
            var buffer = [UInt8](repeating: 0, count: 4096)
            let deadline = Date().addingTimeInterval(timeoutSeconds)
            while Date() < deadline {
                let n = read(fd, &buffer, buffer.count)
                if n > 0 {
                    if output.count < maxBytes {
                        output.append(contentsOf: buffer.prefix(min(n, maxBytes - output.count)))
                    }
                } else {
                    break
                }
            }
        }
        var waitStatus: Int32 = 0
        _ = wait(&waitStatus)
        let exitCode: Int32 = (waitStatus & 0x7f) == 0 ? ((waitStatus >> 8) & 0xff) : -1
        return PrivilegeOutcome(
            resultCode: exitCode == 0 ? .ok : .failed,
            exitStatus: exitCode,
            durationMs: elapsedMs(since: start),
            output: output
        )
    }

    private func elapsedMs(since start: Date) -> Int64 {
        max(0, Int64(Date().timeIntervalSince(start) * 1000))
    }
}
#endif

/// Host-callable elevator for Apple platforms (ADR: docs/adr-privilege.md, Decisions 3, 4, 6, 9).
public struct PrivilegeElevator: Sendable {
    private let executor: AuthorizationExecutor?

    public init(executor: AuthorizationExecutor? = nil) {
        if let executor {
            self.executor = executor
        } else {
            #if os(macOS)
            self.executor = MacOSAuthorizationServicesExecutor()
            #else
            self.executor = nil
            #endif
        }
    }

    /// Writes the intent record to Apple unified logging (best-effort; Decision 9).
    public static func writeOSLog(intentSummary: String) {
        #if canImport(os)
        if #available(macOS 11.0, iOS 14.0, *) {
            let logger = Logger(subsystem: "app.xallet.ext", category: "privilege")
            logger.notice("\(intentSummary, privacy: .public)")
        }
        #endif
    }

    /// Verifies the request and artifact digest, writes the OS log intent,
    /// and invokes macOS Authorization Services (or returns `.unsupported` on iOS).
    public func elevate(_ request: PrivilegeRequest) -> PrivilegeOutcome {
        guard let executor else {
            return PrivilegeOutcome(
                resultCode: .unsupported,
                exitStatus: -1,
                error: "elevated execution is unsupported on this platform"
            )
        }
        if let err = PrivilegeValidation.validate(request) {
            return PrivilegeOutcome(resultCode: .denied, exitStatus: -1, error: err)
        }
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: request.executablePath, isDirectory: &isDir), !isDir.boolValue else {
            return PrivilegeOutcome(
                resultCode: .denied,
                exitStatus: -1,
                error: "executable artifact does not exist or is a directory"
            )
        }
        do {
            let actual = try PrivilegeValidation.sha256File(at: request.executablePath)
            if actual != request.expectedArtifactSHA256 {
                return PrivilegeOutcome(
                    resultCode: .denied,
                    exitStatus: -1,
                    error: "artifact SHA-256 mismatch immediately before escalation"
                )
            }
        } catch {
            return PrivilegeOutcome(
                resultCode: .error,
                exitStatus: -1,
                error: "failed to hash artifact: \(error.localizedDescription)"
            )
        }

        Self.writeOSLog(
            intentSummary: "ext.privilege intent id=\(request.callID) package=\(request.packageID) operation=\(request.operation) digest=\(request.packageDigest) user=\(request.user) product=\(request.product)"
        )

        return executor.execute(
            executablePath: request.executablePath,
            arguments: request.arguments,
            timeoutSeconds: request.timeoutSeconds
        )
    }
}
