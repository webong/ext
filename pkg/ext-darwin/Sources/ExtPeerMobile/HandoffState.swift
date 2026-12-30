import Foundation

/// A JSON object kept in a file and changed under an exclusive lock, which every process that
/// opens the same file takes too: an app and its extensions, or two launches of one app that iOS
/// woke twice. Handoff state lives in one of these when it must outlive the process, as it must
/// on iOS, which ends a suspended app whenever it likes.
///
/// Writes replace the file atomically. On iOS the file is readable after the user has unlocked
/// the device once since it started, so a background wake can use it while the device is locked.
final class HandoffStateFile: @unchecked Sendable {
    let url: URL
    private let lock = NSLock()

    init(url: URL) {
        self.url = url
    }

    /// Runs `body` on the file's object and writes back what it leaves. A missing file is an empty
    /// object; one that is not a JSON object is an error, never silently emptied.
    func update<T>(_ body: (inout [String: Any]) throws -> T) throws -> T {
        try lock.withLock {
            let directory = url.deletingLastPathComponent()
            do {
                try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
            } catch {
                throw MobilePeerError.io
            }
            let fd = open(url.path + ".lock", O_RDWR | O_CREAT | O_CLOEXEC, 0o600)
            guard fd >= 0 else { throw MobilePeerError.io }
            defer { close(fd) }
            guard flock(fd, LOCK_EX) == 0 else { throw MobilePeerError.io }
            defer { flock(fd, LOCK_UN) }

            var object: [String: Any] = [:]
            if FileManager.default.fileExists(atPath: url.path) {
                guard let data = try? Data(contentsOf: url),
                      let parsed = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
                    throw MobilePeerError.io
                }
                object = parsed
            }
            let result = try body(&object)
            do {
                let data = try JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
                #if os(iOS) || os(tvOS) || os(watchOS) || os(visionOS)
                try data.write(to: url, options: [.atomic, .completeFileProtectionUntilFirstUserAuthentication])
                #else
                try data.write(to: url, options: [.atomic])
                #endif
            } catch {
                throw MobilePeerError.io
            }
            return result
        }
    }
}
