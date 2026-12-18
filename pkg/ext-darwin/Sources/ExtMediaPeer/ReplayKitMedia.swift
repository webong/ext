#if os(iOS)
import AVFoundation
import CoreImage
import CoreMedia
import ExtPluginGuest
import ExtSystem
import Foundation
import ImageIO
import ReplayKit

/// A local app action starts ReplayKit. A remote operation cannot prompt
/// for OS permission or start a recorder. Retain the peer while the app
/// connection is active and close it on disconnect or loss of approval.
@available(iOSApplicationExtension, unavailable)
public enum ReplayKitMedia {
    @MainActor
    public static func start(in peer: MediaPeer, endpointID: String, name: String, kinds: Set<MediaKind>) async throws {
        let selection = try ReplayKitSelection(id: endpointID, name: name, kinds: kinds)
        let sink = ReplayKitSink()
        let capture = SystemDeviceCapture(sink: sink)
        do {
            try await capture.start(systemAudio: kinds.contains(.appAudio), microphone: kinds.contains(.microphone))
        } catch {
            let failure = error as NSError
            if failure.domain == RPRecordingErrorDomain,
               [RPRecordingErrorCode.userDeclined.rawValue, RPRecordingErrorCode.disabled.rawValue,
                RPRecordingErrorCode.entitlements.rawValue].contains(failure.code) {
                throw RemoteError(code: "denied", message: "ReplayKit recording authorization denied")
            }
            throw error
        }
        do {
            try Task.checkCancellation()
            let source = try peer.approve(selection.endpoint) {
                // Keeping the capture and sink here gives the registration
                // ownership of the native recorder after consent succeeds.
                _ = sink
                try? await capture.stop()
            }
            sink.attach(source)
        } catch {
            try? await capture.stop()
            throw error
        }
    }
}

/// Subclass in a ReplayKit Broadcast Upload Extension. The subclass supplies
/// its own authenticated peer and locally verified purpose and sample types.
/// This class has no network, app-group, or cross-process discovery policy.
open class MediaBroadcastHandler: SystemBroadcastHandler, @unchecked Sendable {
    public struct Approval: Sendable {
        public let peer: MediaPeer
        public let endpointID: String
        public let name: String
        public let kinds: Set<MediaKind>

        public init(peer: MediaPeer, endpointID: String, name: String, kinds: Set<MediaKind>) {
            self.peer = peer
            self.endpointID = endpointID
            self.name = name
            self.kinds = kinds
        }
    }

    private var activeSink: ReplayKitSink?

    /// Called only after iOS starts the selected broadcast extension. Verify
    /// approval from the app here. Throw to end an unapproved broadcast.
    open func approvedBroadcast(setupInfo: [String: NSObject]?) throws -> Approval {
        throw RemoteError(code: "denied", message: "no approved broadcast")
    }

    public final override func makeSink(setupInfo: [String: NSObject]?) throws -> SystemDeviceCaptureSink {
        let approval = try approvedBroadcast(setupInfo: setupInfo)
        let selection = try ReplayKitSelection(id: approval.endpointID, name: approval.name, kinds: approval.kinds)
        let sink = ReplayKitSink()
        let source = try approval.peer.approve(selection.endpoint) { [weak self] in
            await MainActor.run { [weak self] in
                // The system may have ended the broadcast while this
                // cleanup was waiting to run.
                guard sink.claimBroadcastStop() else { return }
                self?.finishBroadcastWithError(NSError(
                    domain: "io.github.webong.ext.media", code: 1,
                    userInfo: [NSLocalizedDescriptionKey: "Ext media session ended"]
                ))
            }
        }
        sink.attach(source)
        activeSink = sink
        return sink
    }

    open override func broadcastPaused() {
        super.broadcastPaused()
        activeSink?.discardSamples()
    }

    open override func broadcastFinished() {
        super.broadcastFinished()
        activeSink = nil
    }
}

private struct ReplayKitSelection {
    let endpoint: MediaEndpoint

    init(id: String, name: String, kinds: Set<MediaKind>) throws {
        guard !kinds.isEmpty else { throw RemoteError(code: "invalid", message: "no ReplayKit sample type selected") }
        var formats: [MediaFormat] = []
        if kinds.contains(.video) { formats.append(.jpeg) }
        if !kinds.subtracting([.video]).isEmpty { formats.append(.floatPCM) }
        endpoint = MediaEndpoint(id: id, name: name, kinds: MediaKind.allCases.filter(kinds.contains), formats: formats)
    }
}

private final class ReplayKitSink: SystemDeviceCaptureSink, @unchecked Sendable {
    private let lock = NSLock()
    private let context = CIContext(options: [.cacheIntermediates: false])
    private let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
    private var source: MediaSource?
    private var ended = false
    private var lastVideo: UInt64 = 0

    func attach(_ source: MediaSource) {
        let shouldFinish = lock.withLock {
            guard !ended else { return true }
            self.source = source
            return false
        }
        if shouldFinish { source.finish() }
    }

    func receive(_ sample: CMSampleBuffer, kind: RPSampleBufferType) {
        let selected: MediaKind
        switch kind {
        case .video: selected = .video
        case .audioApp: selected = .appAudio
        case .audioMic: selected = .microphone
        @unknown default: return
        }
        guard let source = lock.withLock({ source }), source.wants(selected) else { return }
        switch selected {
        case .video: encodeImage(sample, into: source)
        case .appAudio, .microphone: encodePCM(sample, kind: selected, into: source)
        }
    }

    func mediaStopped(error: Error?) {
        let source = lock.withLock {
            ended = true
            let current = self.source
            self.source = nil
            return current
        }
        source?.finish()
    }

    func discardSamples() {
        lock.withLock { source }?.discardSamples()
    }

    func claimBroadcastStop() -> Bool {
        lock.withLock {
            guard !ended else { return false }
            ended = true
            source = nil
            return true
        }
    }

    private func encodeImage(_ sample: CMSampleBuffer, into source: MediaSource) {
        let allowed = lock.withLock {
            let now = DispatchTime.now().uptimeNanoseconds
            guard now - lastVideo >= 100_000_000 else { return false }
            lastVideo = now
            return true
        }
        guard allowed, let buffer = CMSampleBufferGetImageBuffer(sample) else { return }
        let image = CIImage(cvPixelBuffer: buffer)
        let value = CMGetAttachment(sample, key: RPVideoSampleOrientationKey as CFString, attachmentModeOut: nil)
        let exif = (value as? NSNumber)?.int32Value ?? 1
        let oriented = (1...8).contains(exif) ? image.oriented(forExifOrientation: exif) : image
        let extent = oriented.extent
        guard extent.width > 0, extent.height > 0, extent.width <= 8_192, extent.height <= 8_192 else { return }
        let scale = min(1, 640 / max(extent.width, extent.height))
        let transformed = oriented
            .transformed(by: CGAffineTransform(translationX: -extent.minX, y: -extent.minY))
            .transformed(by: CGAffineTransform(scaleX: scale, y: scale))
        let width = max(1, Int(transformed.extent.width.rounded(.down)))
        let height = max(1, Int(transformed.extent.height.rounded(.down)))
        let bounded = transformed.cropped(to: CGRect(x: 0, y: 0, width: width, height: height))
        let quality = CIImageRepresentationOption(rawValue: kCGImageDestinationLossyCompressionQuality as String)
        if let jpeg = context.jpegRepresentation(of: bounded, colorSpace: colorSpace, options: [quality: 0.55]) {
            source.video(jpeg, width: width, height: height)
        }
    }

    private func encodePCM(_ sample: CMSampleBuffer, kind: MediaKind, into source: MediaSource) {
        guard let description = CMSampleBufferGetFormatDescription(sample),
              let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(description)?.pointee,
              asbd.mFormatID == kAudioFormatLinearPCM,
              (8_000...192_000).contains(asbd.mSampleRate),
              asbd.mSampleRate.rounded() == asbd.mSampleRate,
              (1...8).contains(asbd.mChannelsPerFrame) else { return }
        let frames = CMSampleBufferGetNumSamples(sample)
        let channels = Int(asbd.mChannelsPerFrame)
        let bytesPerFrame = channels * MemoryLayout<Float>.size
        guard frames > 0, frames <= MediaPeer.maxSampleBytes / bytesPerFrame else { return }
        // The reusable Ext converter already checks the input shape and
        // performs interleaving. A fresh stream provides a known 44-byte
        // WAV header, which the media wire represents as explicit metadata.
        guard var converter = try? Float32WAVStream(maxFrames: frames, maxChunkBytes: frames * bytesPerFrame + 44),
              let chunk = try? converter.append(sample) else { return }
        source.audio(Data(chunk.dropFirst(44)), kind: kind, format: .floatPCM,
                     sampleRate: Int(asbd.mSampleRate), channels: channels)
    }
}
#endif
