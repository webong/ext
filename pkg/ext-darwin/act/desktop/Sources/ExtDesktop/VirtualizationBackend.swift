import Foundation

#if os(macOS) && canImport(Virtualization)
import Virtualization

/// Image and resource configuration for `VirtualizationVMBackend`.
public enum VirtualizationImageConfig: Equatable, Sendable {
    /// A prepared macOS VM bundle containing `disk.img`, `aux.img`, `hardware-model.bin`, and
    /// `machine-id.bin` (Apple Silicon only).
    case macOS(bundleDirectory: URL, cpuCount: Int = 2, memoryBytes: UInt64 = 4 * 1024 * 1024 * 1024, controlPort: UInt32 = 5001)
    /// A Linux desktop VM image (kernel, optional initrd, root disk, kernel command line).
    case linux(kernelURL: URL, initialRamdiskURL: URL? = nil, diskURL: URL, commandLine: String = Self.linuxCommandLine, cpuCount: Int = 2, memoryBytes: UInt64 = 2 * 1024 * 1024 * 1024, controlPort: UInt32 = 5001)

    /// Boots the image that `scripts/linux-desktop-vm.sh` builds.
    public static let linuxCommandLine = "console=hvc0 root=/dev/vda rw quiet panic=-1 init=/sbin/ext-init"

    var isLinux: Bool { if case .linux = self { return true } else { return false } }

    public var controlPort: UInt32 {
        switch self {
        case .macOS(_, _, _, let port), .linux(_, _, _, _, _, _, let port):
            return port
        }
    }
}

/// Ext's macOS VM desktop provider built directly on Apple's `Virtualization.framework`
/// (`docs/adr-agent-desktop.md`, decision 10).
public final class VirtualizationVMBackend: DesktopBackend {
    public let boundary = "kernel"
    /// Apple's macOS licence allows two macOS VMs at a time on one host. Linux VMs don't count toward it.
    public let maxDesktops: Int
    public let imageConfig: VirtualizationImageConfig
    public let cloneDirectory: URL

    public init(imageConfig: VirtualizationImageConfig, cloneDirectory: URL = FileManager.default.temporaryDirectory) {
        if case .macOS = imageConfig { maxDesktops = 2 } else { maxDesktops = 16 }
        self.imageConfig = imageConfig
        self.cloneDirectory = cloneDirectory
    }

    /// Reports whether this Mac supports Virtualization.framework.
    public static var isSupported: Bool {
        VZVirtualMachine.isSupported
    }

    /// Builds and validates a `VZVirtualMachineConfiguration` for the requested display geometry
    /// and cloned disk image without starting the VM.
    public func makeConfiguration(size: DesktopSize, diskURL: URL, auxURL: URL? = nil, consoleURL: URL? = nil) throws -> VZVirtualMachineConfiguration {
        guard VZVirtualMachine.isSupported else {
            throw DesktopError.unsupported("Virtualization.framework is unsupported on this host")
        }
        let config = VZVirtualMachineConfiguration()
        let pixelWidth = Int((Double(size.width) * size.scale).rounded())
        let pixelHeight = Int((Double(size.height) * size.scale).rounded())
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
            let ppi = Int((72.0 * size.scale).rounded())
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
            bootLoader.commandLine = "\(commandLine) ext.port=\(imageConfig.controlPort)"
            config.bootLoader = bootLoader
            config.platform = VZGenericPlatformConfiguration()
            config.cpuCount = max(VZVirtualMachineConfiguration.minimumAllowedCPUCount,
                                  min(cpuCount, VZVirtualMachineConfiguration.maximumAllowedCPUCount))
            config.memorySize = max(VZVirtualMachineConfiguration.minimumAllowedMemorySize,
                                    min(memoryBytes, VZVirtualMachineConfiguration.maximumAllowedMemorySize))

            // The guest draws its desktop itself, so the VM has no display and no input device.
            if let consoleURL {
                let console = VZVirtioConsoleDeviceSerialPortConfiguration()
                console.attachment = try VZFileSerialPortAttachment(url: consoleURL, append: false)
                config.serialPorts = [console]
            }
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

    public func open(size: DesktopSize, withinMS: Int64) throws -> DesktopMachine {
        guard VZVirtualMachine.isSupported else {
            throw DesktopError.unsupported("Virtualization.framework is unsupported on this host")
        }
        let deadline = Date().addingTimeInterval(Double(withinMS) / 1000)
        let id = UUID().uuidString.lowercased()
        let instanceDir = cloneDirectory.appendingPathComponent("ext-vm-\(id)", isDirectory: true)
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
            config = try makeConfiguration(size: size, diskURL: clonedDisk, auxURL: clonedAux,
                                           consoleURL: instanceDir.appendingPathComponent("console.log"))
        } catch {
            try? FileManager.default.removeItem(at: instanceDir)
            throw error
        }

        let queue = DispatchQueue(label: "app.ext.desktop.vm.\(id)")
        let vm = queue.sync { VZVirtualMachine(configuration: config, queue: queue) }
        let instance = VirtualizationVMInstance(
            vm: vm,
            queue: queue,
            instanceDir: instanceDir,
            controlPort: imageConfig.controlPort
        )
        do {
            try instance.start(deadline: deadline, linux: imageConfig.isLinux)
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

/// Maps `VZError` codes to the stable `ext.system.surface.desktop/v1` error vocabulary.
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

private final class VirtualizationVMInstance: NSObject, DesktopMachine, VZVirtualMachineDelegate {
    private let vm: VZVirtualMachine
    private let queue: DispatchQueue
    private let instanceDir: URL
    private let controlPort: UInt32
    private let stateLock = NSLock()
    private var ended = false
    private var guest: DesktopGuest?
    private var connection: VZVirtioSocketConnection?

    var isRunning: Bool { !stateLock.withLock { ended } && guest?.isOpen == true }

    init(vm: VZVirtualMachine, queue: DispatchQueue, instanceDir: URL, controlPort: UInt32) {
        self.vm = vm
        self.queue = queue
        self.instanceDir = instanceDir
        self.controlPort = controlPort
        super.init()
        queue.sync {
            self.vm.delegate = self
        }
    }

    /// Boots the VM and connects to the guest in it.
    func start(deadline: Date, linux: Bool) throws {
        func left() -> Int64 { max(1, Int64(deadline.timeIntervalSinceNow * 1000)) }

        let started: Result<Void, Error>? = answer(withinMS: left()) { done in self.vm.start(completionHandler: done) }
        guard let started else { throw DesktopError.timeout("the desktop's VM did not start in time") }
        if case .failure(let error) = started { throw mapVirtualizationError(error) }

        while guest == nil {
            if stateLock.withLock({ ended }) { throw DesktopError.unavailable("the desktop's VM stopped while it booted\(console())") }
            guard deadline.timeIntervalSinceNow > 0 else {
                throw DesktopError.timeout("the desktop's VM did not boot in time\(console())")
            }
            // The VM refuses the connection until its guest listens.
            if let connection = connect(withinMS: left()) {
                // The connection closes its own descriptor, and the engine closes the one it is given.
                self.connection = connection
                guest = try DesktopGuest(socket: dup(connection.fileDescriptor), timeoutMS: left())
            } else {
                Thread.sleep(forTimeInterval: 0.05)
            }
        }
        // The VM holds its disk open. Without a name it goes with the VM, however this process ends.
        if linux { try? FileManager.default.removeItem(at: instanceDir) }
    }

    func call(contract: String, operation: String, request: Data, withinMS: Int64) throws -> Data {
        guard let guest else { throw DesktopError.unavailable("the desktop's VM is gone") }
        return try guest.call(contract: contract, operation: operation, request: request, timeoutMS: withinMS)
    }

    func stop() throws {
        guest?.end()
        queue.sync {
            connection?.close()
            connection = nil
        }
        let deadline = Date().addingTimeInterval(15)
        var asked = false
        while !queue.sync(execute: { vm.state == .stopped || vm.state == .error }) {
            guard deadline.timeIntervalSinceNow > 0 else { throw DesktopError.timeout("the desktop's VM did not stop") }
            // A VM that is still starting can't be stopped yet.
            if !asked && queue.sync(execute: { vm.canStop }) {
                asked = true
                let stopped: Result<Void, Error>? = answer(withinMS: 15_000) { done in
                    self.vm.stop { error in done(error.map { .failure($0) } ?? .success(())) }
                }
                if case .failure(let error) = stopped, queue.sync(execute: { vm.state != .stopped }) { throw mapVirtualizationError(error) }
            } else {
                Thread.sleep(forTimeInterval: 0.02)
            }
        }
        markEnded()
        try? FileManager.default.removeItem(at: instanceDir)
    }

    // MARK: - VZVirtualMachineDelegate

    func guestDidStop(_ virtualMachine: VZVirtualMachine) {
        markEnded()
    }

    func virtualMachine(_ virtualMachine: VZVirtualMachine, didStopWithError error: Error) {
        markEnded()
    }

    private func markEnded() {
        stateLock.withLock { ended = true }
    }

    // MARK: - The guest in the VM

    private func connect(withinMS: Int64) -> VZVirtioSocketConnection? {
        let connected: Result<VZVirtioSocketConnection, Error>? = answer(withinMS: withinMS) { done in
            guard let device = self.vm.socketDevices.first as? VZVirtioSocketDevice else {
                return done(.failure(DesktopError.unavailable("the VM has no socket")))
            }
            device.connect(toPort: self.controlPort, completionHandler: done)
        }
        return try? connected?.get()
    }

    /// Runs `body` on the VM's queue and waits for the answer it gets; nil when none came in time.
    private func answer<Value>(withinMS: Int64, _ body: @escaping (@escaping (Result<Value, Error>) -> Void) -> Void) -> Result<Value, Error>? {
        let done = DispatchSemaphore(value: 0)
        var result: Result<Value, Error>?
        queue.async {
            body { answer in
                result = answer
                done.signal()
            }
        }
        guard done.wait(timeout: .now() + .milliseconds(Int(withinMS))) == .success else { return nil }
        return result
    }

    /// The end of what the VM printed, for an error message.
    private func console() -> String {
        guard let log = try? Data(contentsOf: instanceDir.appendingPathComponent("console.log")) else { return "" }
        let end = String(decoding: log.suffix(400), as: UTF8.self).split(whereSeparator: \.isNewline).suffix(3).joined(separator: "; ")
        return end.isEmpty ? "" : ": " + String(end.unicodeScalars.filter { !CharacterSet.controlCharacters.contains($0) }.map(Character.init))
    }
}
#endif
