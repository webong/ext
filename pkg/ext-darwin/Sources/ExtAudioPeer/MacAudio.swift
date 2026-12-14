#if os(macOS)
import AVFoundation
import CoreAudio
import CoreGraphics
import CoreMedia
import CryptoKit
import ExtAudio
import ExtPluginGuest
import ExtSystem
import Foundation

/// A snapshot of the desktop routes this provider supports. A vanished route
/// requires another observation and approval before use.
public struct MacAudio: Sendable {
    private struct Device: Sendable {
        let id: AudioDeviceID
        let uid: String

        init?(selector: AudioObjectPropertySelector) {
            var address = AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
                                                     mElement: kAudioObjectPropertyElementMain)
            var value = AudioDeviceID(kAudioObjectUnknown)
            var size = UInt32(MemoryLayout<AudioDeviceID>.size)
            guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &value) == noErr,
                  value != AudioDeviceID(kAudioObjectUnknown),
                  let uid = Self.string(value, kAudioDevicePropertyDeviceUID) else { return nil }
            self.id = value
            self.uid = uid
        }

        var stillPresent: Bool { Self.string(id, kAudioDevicePropertyDeviceUID) == uid }
        var name: String? { Self.string(id, kAudioObjectPropertyName) }

        private static func string(_ id: AudioDeviceID, _ selector: AudioObjectPropertySelector) -> String? {
            var address = AudioObjectPropertyAddress(mSelector: selector, mScope: kAudioObjectPropertyScopeGlobal,
                                                     mElement: kAudioObjectPropertyElementMain)
            var value: Unmanaged<CFString>?
            var size = UInt32(MemoryLayout.size(ofValue: value))
            guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, &value) == noErr else { return nil }
            return value?.takeRetainedValue() as String?
        }
    }

    private enum Route: Sendable {
        case microphone(Device)
        case system(DisplayInfo)
        case output(Device)
    }

    public let endpoints: [AudioEndpoint]
    private let routes: [String: Route]

    @MainActor public init() {
        var endpoints: [AudioEndpoint] = []
        var routes: [String: Route] = [:]
        if let device = Device(selector: kAudioHardwarePropertyDefaultInputDevice), #available(macOS 13, *) {
            let id = Self.opaque("microphone", device.uid)
            endpoints.append(AudioEndpoint(id: id, name: device.name ?? "Microphone", direction: .capture))
            routes[id] = .microphone(device)
        }
        if let device = Device(selector: kAudioHardwarePropertyDefaultOutputDevice) {
            let id = Self.opaque("output", device.uid)
            endpoints.append(AudioEndpoint(id: id, name: device.name ?? "Audio output", direction: .playback))
            routes[id] = .output(device)
        }
        if #available(macOS 13, *), let snapshot = try? SystemSurfaceObserver().observe() {
            for (index, display) in snapshot.displays.prefix(64 - endpoints.count).enumerated() {
                let id = "system-audio:" + display.id
                endpoints.append(AudioEndpoint(id: id, name: "System audio on display \(index + 1)", direction: .capture))
                routes[id] = .system(display)
            }
        }
        self.endpoints = endpoints
        self.routes = routes
    }

    @MainActor
    public func open(_ endpoint: AudioEndpoint, limits: AudioSessionLimits,
                     onEnd: @escaping @Sendable () -> Void) async throws -> any AudioStream {
        try Task.checkCancellation()
        do {
            switch routes[endpoint.id] {
            case .output(let device):
                guard endpoint.direction == .playback, device.stillPresent else { break }
                return MacOutput(try SystemAudioPlayback(deviceID: device.id, maxPacketBytes: limits.maxPacketBytes,
                                                         onRouteEnd: onEnd),
                                 available: { device.stillPresent }, onEnd: onEnd)
            case .microphone(let device):
                guard endpoint.direction == .capture, #available(macOS 13, *), device.stillPresent else { break }
                let stream = MacInput(limits: limits, available: {
                    device.stillPresent && AVCaptureDevice.authorizationStatus(for: .audio) == .authorized
                }, onEnd: onEnd)
                try stream.capture.startMicrophone(deviceID: device.id)
                return stream
            case .system(let display):
                guard endpoint.direction == .capture, #available(macOS 13, *) else { break }
                let stream = MacInput(limits: limits, available: { CGPreflightScreenCaptureAccess() }, onEnd: onEnd)
                try await stream.capture.start(display: display, options: MediaCaptureOptions(
                    systemAudio: true, framesPerSecond: 1, screenVideo: false))
                return stream
            case nil:
                break
            }
        } catch SystemMediaCaptureError.permissionDenied {
            throw RemoteError(code: "denied", message: "macOS has not authorized this audio source")
        } catch SystemMediaCaptureError.displayUnavailable {
            throw RemoteError(code: "unavailable", message: "selected display is unavailable")
        } catch let error as SystemAudioPlaybackError {
            throw RemoteError(code: error.code, message: "playback device could not be opened")
        } catch is CancellationError {
            throw CancellationError()
        } catch {
            throw RemoteError(code: "io", message: "audio device could not be opened")
        }
        throw RemoteError(code: "unavailable", message: "selected audio route is unavailable")
    }

    private static func opaque(_ kind: String, _ uid: String) -> String {
        kind + ":" + SHA256.hash(data: Data(uid.utf8)).prefix(16).map { String(format: "%02x", $0) }.joined()
    }
}

private final class MacOutput: AudioStream {
    private let playback: SystemAudioPlayback
    private let available: @Sendable () -> Bool
    private let onEnd: @Sendable () -> Void

    init(_ playback: SystemAudioPlayback, available: @escaping @Sendable () -> Bool, onEnd: @escaping @Sendable () -> Void) {
        self.playback = playback
        self.available = available
        self.onEnd = onEnd
    }

    func write(_ pcm: Data) throws {
        guard available() else {
            playback.close()
            onEnd()
            throw RemoteError(code: "unavailable", message: "selected output route ended")
        }
        do { try playback.write(pcm) }
        catch let error as SystemAudioPlaybackError { throw RemoteError(code: error.code, message: "playback write failed") }
    }

    func close() async { playback.close() }
}

@available(macOS 13, *)
private final class MacInput: SystemMediaSink, AudioStream, @unchecked Sendable {
    @MainActor private(set) lazy var capture = SystemMediaCapture(sink: self)
    private let lock = NSLock()
    private let packetBytes: Int
    private let available: @Sendable () -> Bool
    private let onEnd: @Sendable () -> Void
    private var bytes = Data()
    private var closed = false
    private var converter: AVAudioConverter?
    private let targetFormat = AVAudioFormat(standardFormatWithSampleRate: 48_000, channels: 2)!

    init(limits: AudioSessionLimits, available: @escaping @Sendable () -> Bool, onEnd: @escaping @Sendable () -> Void) {
        packetBytes = limits.maxPacketBytes
        self.available = available
        self.onEnd = onEnd
    }

    func read() throws -> Data? {
        guard available() else {
            mediaStopped(error: nil)
            throw RemoteError(code: "unavailable", message: "selected capture route ended")
        }
        lock.lock()
        defer { lock.unlock() }
        guard !closed, !bytes.isEmpty else { return nil }
        let count = min(bytes.count, packetBytes)
        let packet = Data(bytes.prefix(count))
        bytes.removeFirst(count)
        return packet
    }

    func close() async {
        clear()
        try? await capture.stop()
    }

    private func clear() {
        lock.lock()
        defer { lock.unlock() }
        closed = true
        bytes.removeAll()
        converter = nil
    }

    func screenSample(_ sample: CMSampleBuffer) {}

    func mediaStopped(error: Error?) {
        clear()
        onEnd()
    }

    func systemAudioSample(_ sample: CMSampleBuffer) {
        let frames = CMSampleBufferGetNumSamples(sample)
        guard (1...8192).contains(frames),
              let native = CMSampleBufferGetFormatDescription(sample),
              let stream = CMAudioFormatDescriptionGetStreamBasicDescription(native),
              stream.pointee.mSampleRate >= 8_000, stream.pointee.mChannelsPerFrame <= 8,
              let format = AVAudioFormat(streamDescription: stream),
              let pcm = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: AVAudioFrameCount(frames))
        else { return }
        pcm.frameLength = AVAudioFrameCount(frames)
        guard CMSampleBufferCopyPCMDataIntoAudioBufferList(sample, at: 0, frameCount: Int32(frames),
                                                       into: pcm.mutableAudioBufferList) == noErr
        else { return }
        append(pcm)
    }

    func microphoneSample(_ buffer: AVAudioPCMBuffer, at time: AVAudioTime) { append(buffer) }

    private func append(_ input: AVAudioPCMBuffer) {
        lock.lock()
        defer { lock.unlock() }
        guard !closed, (1...8192).contains(input.frameLength), input.format.sampleRate >= 8_000 else { return }
        if converter?.inputFormat != input.format {
            converter = AVAudioConverter(from: input.format, to: targetFormat)
        }
        let capacity = AVAudioFrameCount(ceil(Double(input.frameLength) * 48_000 / input.format.sampleRate)) + 32
        guard let converter, let output = AVAudioPCMBuffer(pcmFormat: targetFormat, frameCapacity: capacity) else { return }
        var supplied = false
        let status = converter.convert(to: output, error: nil) { _, state in
            state.pointee = supplied ? .noDataNow : .haveData
            if supplied { return nil }
            supplied = true
            return input
        }
        guard status != .error, let samples = output.floatChannelData else { return }
        let keptFrames = min(Int(output.frameLength), packetBytes)
        guard keptFrames > 0 else { return }
        let keptBytes = keptFrames * 4
        let evicted = max(0, bytes.count + keptBytes - packetBytes * 4)
        bytes.removeFirst(evicted)
        var pcm = Data(count: keptBytes)
        pcm.withUnsafeMutableBytes { (target: UnsafeMutableRawBufferPointer) in
            for frame in 0..<keptFrames {
                let source = Int(output.frameLength) - keptFrames + frame
                for channel in 0..<2 {
                    let sample = samples[channel][source]
                    let bounded = sample.isFinite ? min(32_767, max(-32_768, sample * 32_768)) : 0
                    let value = UInt16(bitPattern: Int16(bounded))
                    target[frame * 4 + channel * 2] = UInt8(truncatingIfNeeded: value)
                    target[frame * 4 + channel * 2 + 1] = UInt8(value >> 8)
                }
            }
        }
        bytes.append(pcm)
    }
}
#endif
