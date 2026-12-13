import Foundation

#if os(macOS)
import AppKit

public enum AppleEventValue: Equatable, Sendable {
    case string(String)
    case boolean(Bool)
    case integer(Int32)
    case number(Double)
    case none
}

public struct AppleEventParameter: Equatable, Sendable {
    public let keyword: String
    public let value: AppleEventValue

    public init(keyword: String, value: AppleEventValue) {
        self.keyword = keyword
        self.value = value
    }
}

/// One running application instance. A restarted application needs a new selection.
public struct AppleEventTarget: Codable, Equatable, Sendable {
    public let bundleIdentifier: String
    public let processIdentifier: Int32
    public let launchMilliseconds: Int64

    public init(bundleIdentifier: String, processIdentifier: Int32, launchMilliseconds: Int64) {
        self.bundleIdentifier = bundleIdentifier
        self.processIdentifier = processIdentifier
        self.launchMilliseconds = launchMilliseconds
    }
}

public enum SystemAppleEventError: Error, Equatable {
    case invalidInput, targetUnavailable, nativeFailure, denied, timeout, tooLarge, unsupportedReply

    public var code: String {
        switch self {
        case .invalidInput: return "invalid"
        case .targetUnavailable: return "not_found"
        case .nativeFailure: return "io"
        case .denied: return "denied"
        case .timeout: return "timeout"
        case .tooLarge: return "too_large"
        case .unsupportedReply: return "unsupported"
        }
    }
}

/// Typed native Apple Events. Command mappings and approval stay with the owner.
/// This API never launches a target. macOS Automation consent still applies to
/// the sending application, which must supply its own purpose string/entitlement.
public enum SystemAppleEvent {
    public static func target(bundleIdentifier: String) throws -> AppleEventTarget {
        guard validBundle(bundleIdentifier) else { throw SystemAppleEventError.invalidInput }
        let applications = NSRunningApplication.runningApplications(withBundleIdentifier: bundleIdentifier)
        guard applications.count == 1, let application = applications.first else {
            throw SystemAppleEventError.targetUnavailable
        }
        return try target(processIdentifier: application.processIdentifier)
    }

    public static func target(processIdentifier: Int32) throws -> AppleEventTarget {
        guard processIdentifier > 0,
              let application = NSRunningApplication(processIdentifier: processIdentifier), !application.isTerminated,
              let bundle = application.bundleIdentifier, validBundle(bundle), let launch = application.launchDate else {
            throw SystemAppleEventError.targetUnavailable
        }
        return AppleEventTarget(bundleIdentifier: bundle, processIdentifier: processIdentifier,
                                launchMilliseconds: Int64(launch.timeIntervalSince1970 * 1_000))
    }

    public static func send(bundleIdentifier: String, eventClass: String, eventID: String,
                            parameters: [AppleEventParameter] = [], timeout: TimeInterval = 30) throws -> AppleEventValue {
        try send(target: target(bundleIdentifier: bundleIdentifier), eventClass: eventClass,
                 eventID: eventID, parameters: parameters, timeout: timeout)
    }

    public static func send(target selection: AppleEventTarget, eventClass: String, eventID: String,
                            parameters: [AppleEventParameter] = [], timeout: TimeInterval = 30,
                            maxReplyBytes: Int = 1_048_576) throws -> AppleEventValue {
        guard timeout.isFinite, timeout > 0, timeout <= 300, parameters.count <= 64,
              (1...1_048_576).contains(maxReplyBytes), validBundle(selection.bundleIdentifier),
              selection.processIdentifier > 0, selection.launchMilliseconds > 0 else {
            throw SystemAppleEventError.invalidInput
        }
        let nativeClass = try fourCharacterCode(eventClass), nativeID = try fourCharacterCode(eventID)
        var keywords = Set<String>()
        // Validate and construct all arguments before checking the selected process or dispatching.
        let arguments = try parameters.map { parameter -> (OSType, NSAppleEventDescriptor) in
            guard keywords.insert(parameter.keyword).inserted else { throw SystemAppleEventError.invalidInput }
            return (try fourCharacterCode(parameter.keyword), try descriptor(parameter.value))
        }
        guard try target(processIdentifier: selection.processIdentifier) == selection else {
            throw SystemAppleEventError.targetUnavailable
        }
        let event = NSAppleEventDescriptor(eventClass: nativeClass, eventID: nativeID,
            targetDescriptor: NSAppleEventDescriptor(processIdentifier: selection.processIdentifier),
            returnID: AEReturnID(kAutoGenerateReturnID), transactionID: AETransactionID(kAnyTransactionID))
        for (keyword, value) in arguments { event.setParam(value, forKeyword: keyword) }
        let reply: NSAppleEventDescriptor
        do { reply = try event.sendEvent(options: [.waitForReply], timeout: timeout) }
        catch { throw nativeError((error as NSError).code) }
        if let failure = reply.paramDescriptor(forKeyword: keyErrorNumber), failure.int32Value != 0 {
            throw nativeError(Int(failure.int32Value))
        }
        return try decode(reply.paramDescriptor(forKeyword: keyDirectObject), maxBytes: maxReplyBytes)
    }

    static func nativeError(_ status: Int) -> SystemAppleEventError {
        switch status {
        case -1743: return .denied // errAEEventNotPermitted
        case -1712: return .timeout // errAETimeout
        case -600, -609: return .targetUnavailable // process/connection no longer exists
        case -1708: return .unsupportedReply // event not handled
        default: return .nativeFailure
        }
    }

    static func fourCharacterCode(_ value: String) throws -> OSType {
        let bytes = Array(value.utf8)
        guard bytes.count == 4, bytes.allSatisfy({ (32...126).contains($0) }) else {
            throw SystemAppleEventError.invalidInput
        }
        return bytes.reduce(OSType(0)) { ($0 << 8) | OSType($1) }
    }

    private static func validBundle(_ value: String) -> Bool {
        !value.isEmpty && value.utf8.count <= 1_024 && !value.contains("\0")
    }

    private static func descriptor(_ value: AppleEventValue) throws -> NSAppleEventDescriptor {
        switch value {
        case .string(let text):
            guard text.utf8.count <= 1_048_576 else { throw SystemAppleEventError.tooLarge }
            return NSAppleEventDescriptor(string: text)
        case .boolean(let boolean): return NSAppleEventDescriptor(boolean: boolean)
        case .integer(let integer): return NSAppleEventDescriptor(int32: integer)
        case .number(let number):
            guard number.isFinite else { throw SystemAppleEventError.invalidInput }
            return NSAppleEventDescriptor(double: number)
        case .none: throw SystemAppleEventError.invalidInput
        }
    }

    static func decode(_ value: NSAppleEventDescriptor?, maxBytes: Int) throws -> AppleEventValue {
        guard let value, value.descriptorType != typeNull else { return .none }
        guard value.data.count <= maxBytes else { throw SystemAppleEventError.tooLarge }
        switch value.descriptorType {
        case typeBoolean, typeTrue, typeFalse: return .boolean(value.booleanValue)
        case typeSInt16, typeSInt32: return .integer(value.int32Value)
        case typeSInt64, typeUInt32:
            guard let text = value.stringValue, let wide = Int64(text), let narrow = Int32(exactly: wide) else {
                throw SystemAppleEventError.unsupportedReply
            }
            return .integer(narrow)
        case typeIEEE32BitFloatingPoint, typeIEEE64BitFloatingPoint:
            let number = value.doubleValue
            guard number.isFinite else { throw SystemAppleEventError.unsupportedReply }
            return .number(number)
        case typeUnicodeText, typeUTF8Text, typeChar:
            guard let text = value.stringValue else { throw SystemAppleEventError.unsupportedReply }
            guard text.utf8.count <= maxBytes else { throw SystemAppleEventError.tooLarge }
            return .string(text)
        default: throw SystemAppleEventError.unsupportedReply
        }
    }
}
#endif
