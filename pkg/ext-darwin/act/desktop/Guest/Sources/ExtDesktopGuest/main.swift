import CryptoKit
import ExtDesktop
import ExtGuest
import Foundation

#if os(macOS) && canImport(Virtualization)
private func loadImageConfig() throws -> VirtualizationImageConfig {
    let env = ProcessInfo.processInfo.environment
    if let bundle = env["EXT_DESKTOP_MACOS_BUNDLE"], !bundle.isEmpty {
        return .macOS(bundleDirectory: URL(fileURLWithPath: bundle, isDirectory: true))
    }
    if let kernel = env["EXT_DESKTOP_LINUX_KERNEL"], !kernel.isEmpty,
       let disk = env["EXT_DESKTOP_LINUX_DISK"], !disk.isEmpty {
        let initrd = env["EXT_DESKTOP_LINUX_INITRD"].flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0) }
        let cmdline = env["EXT_DESKTOP_LINUX_CMDLINE"] ?? "console=hvc0 root=/dev/vda rw"
        return .linux(kernelURL: URL(fileURLWithPath: kernel), initialRamdiskURL: initrd,
                      diskURL: URL(fileURLWithPath: disk), commandLine: cmdline)
    }
    throw DesktopError.unavailable("set EXT_DESKTOP_MACOS_BUNDLE or EXT_DESKTOP_LINUX_KERNEL and EXT_DESKTOP_LINUX_DISK")
}

private func handle(_ call: Call, manager: DesktopManager) throws -> Data {
    guard call.contract.name == DesktopWire.contractName,
          call.contract.version == DesktopWire.contractVersion else {
        throw RemoteError(code: "unsupported", message: "unknown desktop contract")
    }
    try call.checkDeadline()
    let encoder = JSONEncoder()
    do {
        switch call.operation {
        case "create":
            let request = try call.decodePayload(DesktopCreateRequest.self)
            return try encoder.encode(try manager.create(request))
        case "describe":
            let request = try call.decodePayload(DesktopHandleRequest.self)
            return try encoder.encode(try manager.describe(request))
        case "launch":
            let request = try call.decodePayload(DesktopLaunchRequest.self)
            return try encoder.encode(try manager.launch(request))
        case "windows":
            let request = try call.decodePayload(DesktopWindowsRequest.self)
            return try encoder.encode(try manager.windows(request))
        case "wait":
            let request = try call.decodePayload(DesktopWaitRequest.self)
            return try encoder.encode(try manager.wait(request))
        case "destroy":
            let request = try call.decodePayload(DesktopHandleRequest.self)
            return try encoder.encode(try manager.destroy(request))
        default:
            throw RemoteError(code: "unsupported", message: "unknown desktop operation")
        }
    } catch let error as RemoteError {
        throw error
    } catch let error as DesktopError {
        throw RemoteError(code: error.code, message: error.message)
    } catch is DecodingError {
        throw RemoteError(code: "invalid", message: "invalid desktop request")
    } catch {
        throw RemoteError(code: "unavailable", message: "desktop operation failed")
    }
}

guard CommandLine.arguments.count == 2, CommandLine.arguments[1] == "run" else { exit(2) }
do {
    let binary = URL(fileURLWithPath: CommandLine.arguments[0])
    let revision = SHA256.hash(data: try Data(contentsOf: binary)).map { String(format: "%02x", $0) }.joined()
    let config = try loadImageConfig()
    let manager = DesktopManager(backend: VirtualizationVMBackend(imageConfig: config))
    defer { manager.destroyAll() }

    let descriptor = Descriptor(
        identity: Identity(id: "system.desktop.darwin", revision: revision, version: "1.0.0"),
        contracts: [
            Contract(name: DesktopWire.contractName, version: DesktopWire.contractVersion, operations: [
                Operation(name: "create", surface: "action"),
                Operation(name: "describe", surface: "observation"),
                Operation(name: "launch", surface: "action"),
                Operation(name: "windows", surface: "observation"),
                Operation(name: "wait", surface: "observation"),
                Operation(name: "destroy", surface: "action"),
            ]),
        ]
    )
    let guest = try Guest(descriptor: descriptor, maxCallMilliseconds: Int(DesktopWire.maxCreateTimeoutMS), handler: { call in
        try handle(call, manager: manager)
    })
    try JSONLine.serveStandardIO(guest)
    exit(0)
} catch {
    FileHandle.standardError.write(Data("desktop guest: \(error)\n".utf8))
    exit(1)
}
#else
exit(2)
#endif
