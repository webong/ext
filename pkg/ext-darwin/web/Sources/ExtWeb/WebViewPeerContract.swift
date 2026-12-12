/// Wire records for the app-owned `web.view/v1` capability.
public enum WebViewPeerContract {
    public static let name = "web.view"
    public static let version = "v1"
    public static let describe = "view.describe"
    public static let requestScript = "script.request"
    public static let runScript = "script.run"

    public struct Profile: Codable, Equatable, Sendable {
        public let timing: String
        public let frames: String
        public let world: String

        public init(timing: String, frames: String, world: String) {
            self.timing = timing
            self.frames = frames
            self.world = world
        }
    }

    public struct View: Codable, Equatable, Sendable {
        public let handle: String
        public let scriptIds: [String]
        public let profiles: [Profile]
        public let futureProfiles: [Profile]

        public init(handle: String, scriptIds: [String], profiles: [Profile], futureProfiles: [Profile]) {
            self.handle = handle
            self.scriptIds = scriptIds
            self.profiles = profiles
            self.futureProfiles = futureProfiles
        }
    }

    public struct Grant: Codable, Equatable, Sendable {
        public let grant: String

        public init(grant: String) { self.grant = grant }
    }
}
