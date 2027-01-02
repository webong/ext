#if os(iOS)
import CoreMedia
import CoreVideo
import ExtMediaPeer
import ImageIO
import ReplayKit
import XCTest

final class BroadcastMediaTests: XCTestCase {
    func testBroadcastExtensionRequiresApprovalAndConvertsSelectedVideo() async throws {
        let fixture = try MediaFixture()
        let handler = FixtureBroadcastHandler()
        XCTAssertThrowsError(try handler.makeSink(setupInfo: nil))
        handler.approval = .init(peer: fixture.peer, endpointID: "broadcast", name: "Broadcast fixture", kinds: [.video])
        handler.broadcastStarted(withSetupInfo: nil)
        let native = try videoBuffer()
        try await convertOnce(native)
        let session = try await fixture.open("broadcast", kinds: ["video"])
        handler.processSampleBuffer(native, with: .video)
        let read = try await fixture.invoke("read", ["session": session])
        let sample = try XCTUnwrap(read["sample"] as? [String: Any])
        let bytes = try XCTUnwrap(Data(base64Encoded: XCTUnwrap(sample["bytes"] as? String)))
        let image = try XCTUnwrap(CGImageSourceCreateWithData(bytes as CFData, nil))
        XCTAssertEqual(CGImageSourceGetCount(image), 1)
        XCTAssertEqual(sample["width"] as? Int, 48)
        XCTAssertEqual(sample["height"] as? Int, 32)
        handler.broadcastPaused()
        handler.processSampleBuffer(native, with: .video)
        let paused = try await fixture.invoke("read", ["session": session])
        XCTAssertTrue(paused.isEmpty)
        handler.broadcastFinished()
        try await fixture.expect("canceled", "read", ["session": session])
        await fixture.peer.close()
    }

    /// The first conversion in a process also builds Core Image's pipeline, which on a new simulator takes
    /// longer than a session may sit unread. A broadcast of its own pays for that.
    private func convertOnce(_ native: CMSampleBuffer) async throws {
        let fixture = try MediaFixture()
        let handler = FixtureBroadcastHandler()
        handler.approval = .init(peer: fixture.peer, endpointID: "first", name: "First conversion", kinds: [.video])
        handler.broadcastStarted(withSetupInfo: nil)
        _ = try await fixture.open("first", kinds: ["video"])
        handler.processSampleBuffer(native, with: .video)
        handler.broadcastFinished()
        await fixture.peer.close()
    }

    private func videoBuffer() throws -> CMSampleBuffer {
        var pixels: CVPixelBuffer?
        XCTAssertEqual(CVPixelBufferCreate(kCFAllocatorDefault, 48, 32, kCVPixelFormatType_32BGRA, nil, &pixels), kCVReturnSuccess)
        let image = try XCTUnwrap(pixels)
        CVPixelBufferLockBaseAddress(image, [])
        if let address = CVPixelBufferGetBaseAddress(image) {
            memset(address, 0x59, CVPixelBufferGetDataSize(image))
        }
        CVPixelBufferUnlockBaseAddress(image, [])
        var format: CMVideoFormatDescription?
        XCTAssertEqual(CMVideoFormatDescriptionCreateForImageBuffer(allocator: nil, imageBuffer: image,
                                                                    formatDescriptionOut: &format), noErr)
        var timing = CMSampleTimingInfo(duration: CMTime(value: 1, timescale: 30), presentationTimeStamp: .zero,
                                        decodeTimeStamp: .invalid)
        var sample: CMSampleBuffer?
        XCTAssertEqual(CMSampleBufferCreateReadyWithImageBuffer(allocator: nil, imageBuffer: image,
                                                               formatDescription: try XCTUnwrap(format),
                                                               sampleTiming: &timing, sampleBufferOut: &sample), noErr)
        return try XCTUnwrap(sample)
    }
}

private final class FixtureBroadcastHandler: MediaBroadcastHandler, @unchecked Sendable {
    var approval: Approval?

    override func approvedBroadcast(setupInfo: [String: NSObject]?) throws -> Approval {
        if let approval { return approval }
        return try super.approvedBroadcast(setupInfo: setupInfo)
    }
}
#endif
