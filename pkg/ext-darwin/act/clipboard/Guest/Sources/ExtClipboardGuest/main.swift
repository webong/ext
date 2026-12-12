import AppKit
import CryptoKit
import ExtClipboard
import ExtPluginGuest
import Foundation

private let contractName = "ext.system.clipboard"
private let contractVersion = "v1"
private let pasteboardEnvironment = "EXT_CLIPBOARD_PASTEBOARD"
private let defaultMaximumBytes = 16 * 1024 * 1024
private let defaultFormat = "public.utf8-plain-text"

private struct ClipboardStatus: Encodable {
    let state = "complete"
    let resource: String
}

private struct ReadRequest: Decodable {
    let maxBytes: Int
    let formats: [String]

    enum CodingKeys: String, CodingKey {
        case maxBytes = "max_bytes"
        case formats
    }
}

private struct WriteRequest: Decodable {
    let expectedGeneration: String
    let maxBytes: Int
    let formats: [String]
    let items: [ClipboardItem]

    enum CodingKeys: String, CodingKey {
        case expectedGeneration = "expected_generation"
        case maxBytes = "max_bytes"
        case formats
        case items
    }
}

private struct ClearRequest: Decodable {
    let expectedGeneration: String

    enum CodingKeys: String, CodingKey {
        case expectedGeneration = "expected_generation"
    }
}

@MainActor private var guestPasteboard: NSPasteboard?

private func onMain<T>(_ body: @MainActor () throws -> T) throws -> T {
    try DispatchQueue.main.sync(execute: body)
}

@MainActor
private func selectedPasteboard() throws -> NSPasteboard {
    if let guestPasteboard { return guestPasteboard }
    let board: NSPasteboard?
    if let name = ProcessInfo.processInfo.environment[pasteboardEnvironment] {
        guard !name.isEmpty, name.utf8.count <= 256, !name.contains("\0") else {
            throw ClipboardError.invalidValue
        }
        if name == "general" {
            board = NSPasteboard.general
        } else if name == "private" {
            board = NSPasteboard.withUniqueName()
        } else {
            board = NSPasteboard(name: NSPasteboard.Name(rawValue: name))
        }
    } else {
        board = NSPasteboard.general
    }
    guard let board, !board.name.rawValue.isEmpty else { throw ClipboardError.nativeFailure }
    guestPasteboard = board
    return board
}

@MainActor
private func systemClipboard(maxBytes: Int, formats: [String], allowRead: Bool = false,
                             allowWrite: Bool = false) throws -> SystemClipboard {
    try SystemClipboard(
        policy: ClipboardPolicy(maxBytes: maxBytes, allowedFormats: formats,
                                allowRead: allowRead, allowWrite: allowWrite),
        pasteboard: selectedPasteboard())
}

private func handle(_ call: Call) throws -> Data {
    guard call.contract.name == contractName, call.contract.version == contractVersion else {
        throw RemoteError(code: "unsupported", message: "unknown clipboard contract")
    }
    try call.checkDeadline()
    do {
        switch call.operation {
        case "status":
            let status = try onMain {
                let board = try selectedPasteboard()
                return ClipboardStatus(resource: board.name.rawValue)
            }
            return try JSONEncoder().encode(status)
        case "generation":
            let generation = try onMain {
                try systemClipboard(maxBytes: defaultMaximumBytes, formats: [defaultFormat])
                    .currentGeneration()
            }
            return try JSONEncoder().encode(["generation": generation])
        case "read":
            let request = try call.decodePayload(ReadRequest.self)
            let snapshot = try onMain {
                try systemClipboard(maxBytes: request.maxBytes, formats: request.formats, allowRead: true)
                    .read()
            }
            return try JSONEncoder().encode(snapshot)
        case "write":
            let request = try call.decodePayload(WriteRequest.self)
            let receipt = try onMain {
                try systemClipboard(maxBytes: request.maxBytes, formats: request.formats, allowWrite: true)
                    .write(expectedGeneration: request.expectedGeneration, items: request.items)
            }
            return try JSONEncoder().encode(receipt)
        case "clear":
            let request = try call.decodePayload(ClearRequest.self)
            let receipt = try onMain {
                try systemClipboard(maxBytes: defaultMaximumBytes, formats: [defaultFormat], allowWrite: true)
                    .clear(expectedGeneration: request.expectedGeneration)
            }
            return try JSONEncoder().encode(receipt)
        default:
            throw RemoteError(code: "unsupported", message: "unknown clipboard operation")
        }
    } catch let error as RemoteError {
        throw error
    } catch let error as ClipboardError {
        throw RemoteError(code: error.code, message: "clipboard operation failed")
    } catch is DecodingError {
        throw RemoteError(code: "invalid", message: "invalid clipboard request")
    } catch {
        throw RemoteError(code: "unavailable", message: "clipboard operation failed")
    }
}

guard CommandLine.arguments.count == 2, CommandLine.arguments[1] == "run" else { exit(2) }
do {
    let executable = URL(fileURLWithPath: CommandLine.arguments[0])
    let revision = SHA256.hash(data: try Data(contentsOf: executable))
        .map { String(format: "%02x", $0) }.joined()
    let descriptor = Descriptor(identity: Identity(id: "system.clipboard.macos", revision: revision, version: "1.0.0"),
        contracts: [Contract(name: contractName, version: contractVersion, operations: [
            Operation(name: "status", surface: "observation"),
            Operation(name: "generation", surface: "observation"),
            Operation(name: "read", surface: "observation"),
            Operation(name: "write", surface: "action"),
            Operation(name: "clear", surface: "action"),
        ])])
    let guest = try Guest(descriptor: descriptor, maxCallMilliseconds: 30_000) { call in try handle(call) }
    DispatchQueue.global(qos: .userInitiated).async {
        do { try JSONLine.serveStandardIO(guest); exit(0) }
        catch {
            FileHandle.standardError.write(Data("clipboard guest: protocol failed\n".utf8))
            exit(1)
        }
    }
    RunLoop.main.run()
} catch {
    FileHandle.standardError.write(Data("clipboard guest: startup failed\n".utf8))
    exit(1)
}
