import CExtPledge

/// An error of the desktop contracts, by its stable code (`tests/fixtures/system/codes.json`).
public struct DesktopError: Error, Equatable, Sendable {
    public let code: String
    public let message: String

    /// A code that the contracts don't have becomes `unavailable`.
    public init(code: String, message: String) {
        self.code = String(cString: ext_pledge_surface_code_name(ext_pledge_surface_code_of(code)))
        self.message = message
    }

    public static func invalid(_ message: String) -> DesktopError { DesktopError(code: "invalid", message: message) }
    public static func limit(_ message: String) -> DesktopError { DesktopError(code: "limit", message: message) }
    public static func denied(_ message: String) -> DesktopError { DesktopError(code: "denied", message: message) }
    public static func unsupported(_ message: String) -> DesktopError { DesktopError(code: "unsupported", message: message) }
    public static func timeout(_ message: String) -> DesktopError { DesktopError(code: "timeout", message: message) }
    public static func unavailable(_ message: String) -> DesktopError { DesktopError(code: "unavailable", message: message) }
    public static func canceled(_ message: String) -> DesktopError { DesktopError(code: "canceled", message: message) }
}
