import Foundation

#if os(macOS) && canImport(Virtualization)
import Virtualization

/// Image and resource configuration for `VirtualizationVMBackend`.
public enum VirtualizationImageConfig: Equatable, Sendable {
    /// A prepared macOS VM bundle containing `disk.img`, `aux.img`, `hardware-model.bin`, and
    /// `machine-id.bin` (Apple Silicon only).
    case macOS(bundleDirectory: URL, cpuCount: Int = 2, memoryBytes: UInt64 = 4 * 1024 * 1024 * 1024, controlPort: UInt32 = 5001)
    /// A Linux desktop VM image (kernel, optional initrd, root disk, kernel command line).
    case linux(kernelURL: URL, initialRamdiskURL: URL? = nil, diskURL: URL, commandLine: String = "console=hvc0 root=/dev/vda rw", cpuCount: Int = 2, memoryBytes: UInt64 = 2 * 1024 * 1024 * 1024, controlPort: UInt32 = 5001)

    public var guestOS: DesktopGuestOS {
        switch self {
        case .macOS: return .macOS
        case .linux: return .linux
        }
    }

    public var controlPort: UInt32 {
        switch self {
        case .macOS(_, _, _, let port), .linux(_, _, _, _, _, _, let port):
            return port
        }
    }
}

/// Ext's macOS VM desktop provider built directly on Apple's `Virtualization.framework`
/// (`docs/adr-agent-desktop.md`, decision 10).
public final class VirtualizationVMBackend: DesktopVMBackend {
    public let imageConfig: VirtualizationImageConfig
    public let cloneDirectory: URL

    public var guestOS: DesktopGuestOS { imageConfig.guestOS }

    public init(imageConfig: VirtualizationImageConfig, cloneDirectory: URL = FileManager.default.temporaryDirectory) {
        self.imageConfig = imageConfig
        self.cloneDirectory = cloneDirectory
    }

    /// Reports whether this Mac supports Virtualization.framework.
    public static var isSupported: Bool {
        VZVirtualMachine.isSupported
    }

    /// Builds and validates a `VZVirtualMachineConfiguration` for the requested display geometry
    /// and cloned disk image without starting the VM.
    public func makeConfiguration(spec: DesktopVMSpec, diskURL: URL, auxURL: URL? = nil) throws -> VZVirtualMachineConfiguration {
        guard VZVirtualMachine.isSupported else {
            throw DesktopError.unsupported("Virtualization.framework is unsupported on this host")
        }
        let config = VZVirtualMachineConfiguration()
        let pixelWidth = Int((Double(spec.width) * spec.scale).rounded())
        let pixelHeight = Int((Double(spec.height) * spec.scale).rounded())
        guard pixelWidth >= 1, pixelHeight >= 1 else {
            throw DesktopError.invalid("invalid display pixel dimensions")
        }

        switch imageConfig {
        case .macOS(let bundleDirectory, let cpuCount, let memoryBytes, _):
#if arch(arm64)
            let hwData = try loadRequiredFile(bundleDirectory.appendingPathComponent("hardware-model.bin"))
            guard let hardwareModel = VZMacHardwareModel(dataRepresentation: hwData), hardwareModel.isSupported else {
                throw DesktopError.unsupported("macOS VM hardware model is unsupported on this host")
            }
            let auxPath = auxURL ?? bundleDirectory.appendingPathComponent("aux.img")
            let auxStorage = VZMacAuxiliaryStorage(contentsOf: auxPath)
            let platform = VZMacPlatformConfiguration()
            platform.hardwareModel = hardwareModel
            platform.auxiliaryStorage = auxStorage
            platform.machineIdentifier = VZMacMachineIdentifier()
            config.platform = platform
            config.bootLoader = VZMacOSBootLoader()
            config.cpuCount = max(VZVirtualMachineConfiguration.minimumAllowedCPUCount,
                                  min(cpuCount, VZVirtualMachineConfiguration.maximumAllowedCPUCount))
            config.memorySize = max(VZVirtualMachineConfiguration.minimumAllowedMemorySize,
                                    min(memoryBytes, VZVirtualMachineConfiguration.maximumAllowedMemorySize))

            let graphics = VZMacGraphicsDeviceConfiguration()
            let ppi = Int((72.0 * spec.scale).rounded())
            graphics.displays = [VZMacGraphicsDisplayConfiguration(widthInPixels: pixelWidth,
                                                                   heightInPixels: pixelHeight,
                                                                   pixelsPerInch: max(72, ppi))]
            config.graphicsDevices = [graphics]
            if #available(macOS 14.0, *) {
                config.keyboards = [VZMacKeyboardConfiguration()]
            } else {
                config.keyboards = [VZUSBKeyboardConfiguration()]
            }
            config.pointingDevices = [VZUSBScreenCoordinatePointingDeviceConfiguration()]
#else
            throw DesktopError.unsupported("macOS guests on Virtualization.framework require Apple Silicon")
#endif

        case .linux(let kernelURL, let initialRamdiskURL, _, let commandLine, let cpuCount, let memoryBytes, _):
            guard FileManager.default.fileExists(atPath: kernelURL.path) else {
                throw DesktopError.unavailable("Linux kernel image not found")
            }
            let bootLoader = VZLinuxBootLoader(kernelURL: kernelURL)
            bootLoader.initialRamdiskURL = initialRamdiskURL
            bootLoader.commandLine = commandLine
            config.bootLoader = bootLoader
            config.platform = VZGenericPlatformConfiguration()
            config.cpuCount = max(VZVirtualMachineConfiguration.minimumAllowedCPUCount,
                                  min(cpuCount, VZVirtualMachineConfiguration.maximumAllowedCPUCount))
            config.memorySize = max(VZVirtualMachineConfiguration.minimumAllowedMemorySize,
                                    min(memoryBytes, VZVirtualMachineConfiguration.maximumAllowedMemorySize))

            let graphics = VZVirtioGraphicsDeviceConfiguration()
            graphics.scanouts = [VZVirtioGraphicsScanoutConfiguration(widthInPixels: pixelWidth,
                                                                      heightInPixels: pixelHeight)]
            config.graphicsDevices = [graphics]
            config.keyboards = [VZUSBKeyboardConfiguration()]
            config.pointingDevices = [VZUSBScreenCoordinatePointingDeviceConfiguration()]
        }

        let attachment: VZDiskImageStorageDeviceAttachment
        do {
            attachment = try VZDiskImageStorageDeviceAttachment(url: diskURL, readOnly: false)
        } catch {
            throw DesktopError.unavailable("failed to attach VM disk image: \(error.localizedDescription)")
        }
        config.storageDevices = [VZVirtioBlockDeviceConfiguration(attachment: attachment)]
        config.socketDevices = [VZVirtioSocketDeviceConfiguration()]
        config.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]

        do {
            try config.validate()
        } catch {
            throw mapVirtualizationError(error)
        }
        return config
    }

    public func createVM(spec: DesktopVMSpec) throws -> DesktopVMInstance {
        guard VZVirtualMachine.isSupported else {
            throw DesktopError.unsupported("Virtualization.framework is unsupported on this host")
        }
        let instanceDir = cloneDirectory.appendingPathComponent("ext-vm-\(spec.handle)", isDirectory: true)
        try FileManager.default.createDirectory(at: instanceDir, withIntermediateDirectories: true)

        let clonedDisk = instanceDir.appendingPathComponent("disk.img")
        var clonedAux: URL?
        do {
            switch imageConfig {
            case .macOS(let bundleDirectory, _, _, _):
                let sourceDisk = bundleDirectory.appendingPathComponent("disk.img")
                let sourceAux = bundleDirectory.appendingPathComponent("aux.img")
                guard FileManager.default.fileExists(atPath: sourceDisk.path),
                      FileManager.default.fileExists(atPath: sourceAux.path) else {
                    throw DesktopError.unavailable("macOS VM base bundle is incomplete")
                }
                // APFS copy-on-write clone gives each desktop its own writable disk.
                try FileManager.default.copyItem(at: sourceDisk, to: clonedDisk)
                let auxTarget = instanceDir.appendingPathComponent("aux.img")
                try FileManager.default.copyItem(at: sourceAux, to: auxTarget)
                clonedAux = auxTarget
            case .linux(_, _, let sourceDisk, _, _, _, _):
                guard FileManager.default.fileExists(atPath: sourceDisk.path) else {
                    throw DesktopError.unavailable("Linux VM base disk not found")
                }
                try FileManager.default.copyItem(at: sourceDisk, to: clonedDisk)
            }
        } catch let error as DesktopError {
            try? FileManager.default.removeItem(at: instanceDir)
            throw error
        } catch {
            try? FileManager.default.removeItem(at: instanceDir)
            throw DesktopError.unavailable("failed to clone VM disk: \(error.localizedDescription)")
        }

        let config: VZVirtualMachineConfiguration
        do {
            config = try makeConfiguration(spec: spec, diskURL: clonedDisk, auxURL: clonedAux)
        } catch {
            try? FileManager.default.removeItem(at: instanceDir)
            throw error
        }

        let queue = DispatchQueue(label: "app.ext.desktop.vm.\(spec.handle)")
        let vm = queue.sync { VZVirtualMachine(configuration: config, queue: queue) }
        let instance = VirtualizationVMInstance(
            vm: vm,
            queue: queue,
            spec: spec,
            instanceDir: instanceDir,
            controlPort: imageConfig.controlPort
        )
        do {
            try instance.start(timeoutMS: spec.timeoutMS)
        } catch {
            try? instance.stop()
            throw error
        }
        return instance
    }

    private func loadRequiredFile(_ url: URL) throws -> Data {
        do {
            return try Data(contentsOf: url)
        } catch {
            throw DesktopError.unavailable("required VM file missing: \(url.lastPathComponent)")
        }
    }
}

/// Maps `VZError` codes to the stable `ext.system.desktop/v1` error vocabulary.
public func mapVirtualizationError(_ error: Error) -> DesktopError {
    if let desktopError = error as? DesktopError {
        return desktopError
    }
    let nsError = error as NSError
    if nsError.domain == VZErrorDomain {
        // VZError.Code.virtualMachineLimitExceeded == 6 (Apple's 2-macOS-VM licence cap).
        if nsError.code == VZError.Code.virtualMachineLimitExceeded.rawValue {
            return .limit("concurrent macOS virtual machine limit exceeded")
        }
        if nsError.code == VZError.Code.operationCancelled.rawValue {
            return .canceled("virtual machine operation canceled")
        }
        if nsError.code == VZError.Code.invalidVirtualMachineConfiguration.rawValue {
            if nsError.localizedDescription.contains("com.apple.security.virtualization") ||
                nsError.localizedDescription.localizedCaseInsensitiveContains("entitlement") {
                return .denied(nsError.localizedDescription)
            }
            return .invalid(nsError.localizedDescription)
        }
    }
    if nsError.domain == NSPOSIXErrorDomain && (nsError.code == Int(EACCES) || nsError.code == Int(EPERM)) {
        return .denied(nsError.localizedDescription)
    }
    return .unavailable(nsError.localizedDescription)
}

private final class VirtualizationVMInstance: NSObject, DesktopVMInstance, VZVirtualMachineDelegate {
    let guestOS: DesktopGuestOS
    let boundary = "kernel"
    let displays: [DesktopDisplayInfo]
    let features: DesktopFeatures

    private let vm: VZVirtualMachine
    private let queue: DispatchQueue
    private let instanceDir: URL
    private let controlPort: UInt32
    private let stateLock = NSLock()
    private var currentState: DesktopState = .running

    var state: DesktopState {
        stateLock.lock()
        defer { stateLock.unlock() }
        return currentState
    }

    init(vm: VZVirtualMachine, queue: DispatchQueue, spec: DesktopVMSpec, instanceDir: URL, controlPort: UInt32) {
        self.vm = vm
        self.queue = queue
        self.guestOS = spec.guestOS
        self.instanceDir = instanceDir
        self.controlPort = controlPort
        self.displays = [
            DesktopDisplayInfo(
                id: "display:0",
                bounds: DesktopBounds(x: 0, y: 0, width: spec.width, height: spec.height),
                scale: spec.scale,
                primary: true
            ),
        ]
        // Inside an isolated VM the in-VM surface guest owns the whole session, so every
        // input kind (including pointer-move and keyboard) is supported.
        self.features = DesktopFeatures(
            capture: "available",
            pointer: "available",
            keyboard: "available",
            accessibility: spec.guestOS == .macOS ? "available" : "unsupported",
            inputKinds: [
                "pointer-move", "pointer-click", "pointer-drag",
                "pointer-scroll", "keyboard-text", "keyboard-key",
            ]
        )
        super.init()
        queue.sync {
            self.vm.delegate = self
        }
    }

    func start(timeoutMS: Int64) throws {
        let sem = DispatchSemaphore(value: 0)
        var startError: Error?
        queue.async {
            self.vm.start { result in
                if case .failure(let error) = result {
                    startError = error
                }
                sem.signal()
            }
        }
        let waitResult = sem.wait(timeout: .now() + .milliseconds(Int(min(timeoutMS, Int64(Int.max)))))
        if waitResult == .timedOut {
            throw DesktopError.timeout("virtual machine start timed out")
        }
        if let startError {
            throw mapVirtualizationError(startError)
        }
    }

    func launch(argv: [String], environment: [String: String], timeoutMS: Int64) throws -> DesktopLaunchResponse {
        struct WireLaunch: Encodable {
            let operation = "launch"
            let argv: [String]
            let environment: [String: String]
            let timeout_ms: Int64
        }
        return try callGuestAgent(
            WireLaunch(argv: argv, environment: environment, timeout_ms: timeoutMS),
            responseType: DesktopLaunchResponse.self,
            timeoutMS: timeoutMS
        )
    }

    func windows(limit: Int) throws -> [DesktopWindow] {
        struct WireWindows: Encodable {
            let operation = "windows"
            let limit: Int
        }
        let response = try callGuestAgent(
            WireWindows(limit: limit),
            responseType: DesktopWindowsResponse.self,
            timeoutMS: DesktopWire.maxTimeoutMS
        )
        return response.windows
    }

    func wait(after: String, events: [String], limit: Int, timeoutMS: Int64) throws -> DesktopWaitResponse {
        struct WireWait: Encodable {
            let operation = "wait"
            let after: String
            let events: [String]
            let limit: Int
            let timeout_ms: Int64
        }
        return try callGuestAgent(
            WireWait(after: after, events: events, limit: limit, timeout_ms: timeoutMS),
            responseType: DesktopWaitResponse.self,
            timeoutMS: timeoutMS
        )
    }

    func stop() throws {
        defer {
            markEnded()
            try? FileManager.default.removeItem(at: instanceDir)
        }
        let sem = DispatchSemaphore(value: 0)
        var stopError: Error?
        queue.async {
            guard self.vm.canStop else {
                sem.signal()
                return
            }
            self.vm.stop { error in
                stopError = error
                sem.signal()
            }
        }
        _ = sem.wait(timeout: .now() + .seconds(15))
        if let stopError {
            throw mapVirtualizationError(stopError)
        }
    }

    // MARK: - VZVirtualMachineDelegate

    func guestDidStop(_ virtualMachine: VZVirtualMachine) {
        markEnded()
    }

    func virtualMachine(_ virtualMachine: VZVirtualMachine, didStopWithError error: Error) {
        markEnded()
    }

    private func markEnded() {
        stateLock.lock()
        currentState = .ended
        stateLock.unlock()
    }

    // MARK: - Vsock host-guest control

    private struct AgentEnvelope<Payload: Decodable>: Decodable {
        let ok: Bool
        let payload: Payload?
        let code: String?
        let message: String?
    }

    private func callGuestAgent<Req: Encodable, Resp: Decodable>(
        _ request: Req,
        responseType: Resp.Type,
        timeoutMS: Int64
    ) throws -> Resp {
        guard state == .running else {
            throw DesktopError.unavailable("desktop VM is not running")
        }
        let sem = DispatchSemaphore(value: 0)
        var connectResult: Result<VZVirtioSocketConnection, Error>?
        queue.async {
            guard let socketDevice = self.vm.socketDevices.first as? VZVirtioSocketDevice else {
                connectResult = .failure(DesktopError.unavailable("VM has no vsock device"))
                sem.signal()
                return
            }
            socketDevice.connect(toPort: self.controlPort) { result in
                connectResult = result
                sem.signal()
            }
        }
        if sem.wait(timeout: .now() + .milliseconds(Int(min(timeoutMS, Int64(Int.max))))) == .timedOut {
            throw DesktopError.timeout("guest control connection timed out")
        }
        let connection: VZVirtioSocketConnection
        switch connectResult {
        case .success(let conn):
            connection = conn
        case .failure(let error):
            throw mapVirtualizationError(error)
        case nil:
            throw DesktopError.unavailable("guest control connection failed")
        }
        defer { connection.close() }

        let fd = connection.fileDescriptor
        var line = try JSONEncoder().encode(request)
        line.append(0x0A)
        try line.withUnsafeBytes { raw in
            var written = 0
            while written < raw.count {
                let n = Darwin.write(fd, raw.baseAddress!.advanced(by: written), raw.count - written)
                if n <= 0 {
                    throw DesktopError.unavailable("failed writing to guest control socket")
                }
                written += n
            }
        }

        var buffer = Data()
        var chunk = [UInt8](repeating: 0, count: 4096)
        let deadline = Date().addingTimeInterval(Double(timeoutMS) / 1000.0)
        while Date() < deadline {
            var pfd = pollfd(fd: fd, events: Int16(POLLIN), revents: 0)
            let remainingMS = max(1, Int32(deadline.timeIntervalSinceNow * 1000))
            let ready = poll(&pfd, 1, remainingMS)
            if ready == 0 {
                throw DesktopError.timeout("guest control call timed out")
            }
            if ready < 0 {
                throw DesktopError.unavailable("guest control poll failed")
            }
            let n = Darwin.read(fd, &chunk, chunk.count)
            if n <= 0 { break }
            buffer.append(chunk, count: n)
            if let newline = buffer.firstIndex(of: 0x0A) {
                let frame = buffer.prefix(upTo: newline)
                let envelope = try JSONDecoder().decode(AgentEnvelope<Resp>.self, from: frame)
                if envelope.ok, let payload = envelope.payload {
                    return payload
                }
                throw decodeAgentError(code: envelope.code ?? "unavailable", message: envelope.message ?? "guest error")
            }
            if buffer.count > 16 << 20 {
                throw DesktopError.limit("guest control response exceeded 16 MiB")
            }
        }
        throw DesktopError.timeout("guest control call timed out")
    }

    private func decodeAgentError(code: String, message: String) -> DesktopError {
        switch code {
        case "invalid": return .invalid(message)
        case "stale": return .stale(message)
        case "limit": return .limit(message)
        case "denied": return .denied(message)
        case "unsupported": return .unsupported(message)
        case "timeout": return .timeout(message)
        case "canceled": return .canceled(message)
        default: return .unavailable(message)
        }
    }
}
#endif
