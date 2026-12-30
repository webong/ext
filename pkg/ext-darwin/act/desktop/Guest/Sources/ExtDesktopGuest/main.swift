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
        let cmdline = env["EXT_DESKTOP_LINUX_CMDLINE"] ?? VirtualizationImageConfig.linuxCommandLine
        return .linux(kernelURL: URL(fileURLWithPath: kernel), initialRamdiskURL: initrd,
                      diskURL: URL(fileURLWithPath: disk), commandLine: cmdline)
    }
    throw DesktopError.unavailable("set EXT_DESKTOP_MACOS_BUNDLE or EXT_DESKTOP_LINUX_KERNEL and EXT_DESKTOP_LINUX_DISK")
}

private func handle(_ call: Call, manager: DesktopManager) throws -> Data {
    try call.checkDeadline()
    // The answer needs some of the time too: a call that is late ends this guest and every desktop.
    let time = max(1, Int64(call.remainingMilliseconds) - 500)
    let encoder = JSONEncoder()
    do {
        guard call.contract.name == DesktopWire.contractName else {
            return try manager.forward(contract: call.contract.name, operation: call.operation, payload: call.payload, withinMS: time)
        }
        switch call.operation {
        case "create":
            let request = try call.decodePayload(DesktopCreateRequest.self)
            return try encoder.encode(try manager.create(request, withinMS: time))
        case "describe":
            let request = try call.decodePayload(DesktopHandleRequest.self)
            return try encoder.encode(try manager.describe(request, withinMS: time))
        case "launch":
            let request = try call.decodePayload(DesktopLaunchRequest.self)
            return try encoder.encode(try manager.launch(request, withinMS: time))
        case "windows":
            let request = try call.decodePayload(DesktopWindowsRequest.self)
            return try encoder.encode(try manager.windows(request, withinMS: time))
        case "wait":
            let request = try call.decodePayload(DesktopWaitRequest.self)
            return try encoder.encode(try manager.wait(request, withinMS: time))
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

private func contract(_ name: String, _ operations: [String], observations: Set<String>) -> Contract {
    Contract(name: name, version: "v1", operations: operations.map {
        Operation(name: $0, surface: observations.contains($0) ? "observation" : "action")
    })
}

guard CommandLine.arguments.count == 2, CommandLine.arguments[1] == "run" else { exit(2) }
do {
    let binary = URL(fileURLWithPath: CommandLine.arguments[0])
    let revision = SHA256.hash(data: try Data(contentsOf: binary)).map { String(format: "%02x", $0) }.joined()
    let config = try loadImageConfig()
    let manager = DesktopManager(backend: VirtualizationVMBackend(imageConfig: config))

    let descriptor = Descriptor(
        identity: Identity(id: "system.desktop.darwin", revision: revision, version: "1.0.0"),
        contracts: [
            contract(DesktopWire.contractName, DesktopWire.operations, observations: ["describe", "windows", "wait"]),
            contract(DesktopWire.sessionContract, ["discover", "bind", "describe", "capture", "input", "ax-observe", "ax-read", "ax-set", "ax-perform", "close"],
                     observations: ["discover", "bind", "describe", "capture", "ax-observe", "ax-read"]),
            contract(DesktopWire.mediaContract, ["endpoints", "open", "read", "stop"], observations: ["endpoints", "read"]),
        ]
    )
    let guest = try Guest(descriptor: descriptor, maxCallMilliseconds: UInt32(DesktopWire.maxCreateTimeoutMS), handler: { call in
        try handle(call, manager: manager)
    })
    let served = Result { try JSONLine.serveStandardIO(guest) }
    manager.destroyAll()
    try served.get()
    exit(0)
} catch {
    FileHandle.standardError.write(Data("desktop guest: \(error)\n".utf8))
    exit(1)
}
#else
exit(2)
#endif
