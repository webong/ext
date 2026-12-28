import Foundation
#if os(macOS)
import ExtSurface

/// The versioned system.apple-event/v1 vocabulary. Native command mappings are
/// installed by the owner and cannot be supplied by a remote invocation.
public enum AppleEventContract {
    public static let name = "system.apple-event"
    public static let version = "v1"
    public static let describe = "commands.describe"
    public static let invoke = "command.invoke"
    public static let maximumBytes = 1_048_576

    public enum ValueType: String, Codable, Sendable {
        case string, boolean, integer, number, none
    }

    public struct Value: Codable, Equatable, Sendable {
        public let type: ValueType
        public let native: AppleEventValue

        public init(_ native: AppleEventValue) {
            self.native = native
            switch native {
            case .string: type = .string
            case .boolean: type = .boolean
            case .integer: type = .integer
            case .number: type = .number
            case .none: type = .none
            }
        }

        private enum Keys: String, CodingKey { case type, value }
        private struct AnyKey: CodingKey {
            let stringValue: String
            var intValue: Int? { nil }
            init?(stringValue: String) { self.stringValue = stringValue }
            init?(intValue: Int) { return nil }
        }

        public init(from decoder: Decoder) throws {
            let fields = try decoder.container(keyedBy: AnyKey.self)
            guard Set(fields.allKeys.map(\.stringValue)).isSubset(of: ["type", "value"]) else {
                throw SystemAppleEventError.invalidInput
            }
            let values = try decoder.container(keyedBy: Keys.self)
            type = try values.decode(ValueType.self, forKey: .type)
            switch type {
            case .string: native = .string(try values.decode(String.self, forKey: .value))
            case .boolean: native = .boolean(try values.decode(Bool.self, forKey: .value))
            case .integer: native = .integer(try values.decode(Int32.self, forKey: .value))
            case .number:
                let number = try values.decode(Double.self, forKey: .value)
                guard number.isFinite else { throw SystemAppleEventError.invalidInput }
                native = .number(number)
            case .none:
                guard !values.contains(.value) else { throw SystemAppleEventError.invalidInput }
                native = .none
            }
        }

        public func encode(to encoder: Encoder) throws {
            var values = encoder.container(keyedBy: Keys.self)
            try values.encode(type, forKey: .type)
            switch native {
            case .string(let value): try values.encode(value, forKey: .value)
            case .boolean(let value): try values.encode(value, forKey: .value)
            case .integer(let value): try values.encode(value, forKey: .value)
            case .number(let value): try values.encode(value, forKey: .value)
            case .none: break
            }
        }
    }

    public struct Argument: Codable, Equatable, Sendable {
        public let name: String
        public let type: ValueType
        public init(name: String, type: ValueType) { self.name = name; self.type = type }
    }

    public struct Command: Codable, Equatable, Sendable {
        public let id: String
        public let handle: String
        public let target: AppleEventTarget
        public let arguments: [Argument]
        public let replyType: ValueType
        public let maxArgumentBytes: Int
        public let maxReplyBytes: Int
        public let timeoutMilliseconds: UInt32
    }

    static func validID(_ id: String) -> Bool {
        (1...128).contains(id.utf8.count) && id.utf8.allSatisfy {
            (65...90).contains($0) || (97...122).contains($0) || (48...57).contains($0) || [45, 46, 95].contains($0)
        }
    }
}

/// An owner-configured mapping from one public argument to an Apple Event keyword.
public struct AppleEventCommandParameter: Sendable {
    public let name: String
    public let keyword: String
    public let type: AppleEventContract.ValueType
    public init(name: String, keyword: String, type: AppleEventContract.ValueType) {
        self.name = name; self.keyword = keyword; self.type = type
    }
}

public struct AppleEventCommand: Sendable {
    public let id: String
    public let eventClass: String
    public let eventID: String
    public let parameters: [AppleEventCommandParameter]
    public let replyType: AppleEventContract.ValueType
    public let maxArgumentBytes: Int
    public let maxReplyBytes: Int
    public let timeoutMilliseconds: UInt32

    public init(id: String, eventClass: String, eventID: String,
                parameters: [AppleEventCommandParameter] = [], replyType: AppleEventContract.ValueType,
                maxArgumentBytes: Int = 65_536, maxReplyBytes: Int = 65_536, timeoutMilliseconds: UInt32 = 5_000) {
        self.id = id; self.eventClass = eventClass; self.eventID = eventID; self.parameters = parameters
        self.replyType = replyType; self.maxArgumentBytes = maxArgumentBytes; self.maxReplyBytes = maxReplyBytes
        self.timeoutMilliseconds = timeoutMilliseconds
    }

    func validate() throws {
        func code(_ value: String) -> Bool { value.utf8.count == 4 && value.utf8.allSatisfy { (32...126).contains($0) } }
        guard AppleEventContract.validID(id), code(eventClass), code(eventID), parameters.count <= 64,
              Set(parameters.map(\.name)).count == parameters.count,
              Set(parameters.map(\.keyword)).count == parameters.count,
              parameters.allSatisfy({ AppleEventContract.validID($0.name) && code($0.keyword) && $0.type != .none }),
              (1...AppleEventContract.maximumBytes).contains(maxArgumentBytes),
              (1...AppleEventContract.maximumBytes).contains(maxReplyBytes),
              (1...5_000).contains(timeoutMilliseconds) else { throw SystemAppleEventError.invalidInput }
    }
}

public struct AppleEventInvocation: Sendable {
    public let command: String
    public let target: AppleEventTarget
    public let arguments: [String: AppleEventContract.Value]
}
#endif
