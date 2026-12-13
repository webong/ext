import AppKit
import ExtAppleEventPeer
import ExtPluginGuest
import ExtPluginPeer
import ExtSystem
import Foundation

private func report(_ value: [String: Any]) throws {
    try FileHandle.standardOutput.write(contentsOf:
        JSONSerialization.data(withJSONObject: value, options: [.sortedKeys]) + Data([10]))
}

private actor Owner {
    var armed = false
    func arm() { armed = true }
    func approve(_ call: AppleEventInvocation) throws {
        guard armed else { throw RemoteError(code: "denied", message: "owner denied fixture command") }
        armed = false
    }
}

@MainActor
private final class Application: NSObject, NSApplicationDelegate {
    private var received = 0
    private var publication: PeerPublication?
    private var host: AppleEventCommandHost?
    private let statePath = ProcessInfo.processInfo.environment["EXT_APPLE_EVENT_STATE"]

    private func writeState() throws {
        if let statePath {
            try JSONSerialization.data(withJSONObject: ["pid": getpid(), "count": received], options: [.sortedKeys])
                .write(to: URL(fileURLWithPath: statePath), options: [.atomic])
        }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        Task {
            do { try await run() }
            catch {
                // Fixture diagnostics expose only a typed failure, never arguments/replies.
                let message = (error as? SystemAppleEventError)?.code ?? "fixture_failed"
                FileHandle.standardError.write(Data((message + "\n").utf8))
                exit(1)
            }
        }
    }

    private func run() async throws {
        let args = CommandLine.arguments
        guard args.count >= 2 else { exit(2) }
        if args[1] == "receiver" {
            for event in ["echo", "wait", "huge"] {
                NSAppleEventManager.shared().setEventHandler(self, andSelector: #selector(receive(_:reply:)),
                    forEventClass: code("ExT1"), andEventID: code(event))
            }
            try writeState()
            if statePath != nil {
                while true { try await Task.sleep(nanoseconds: 1_000_000_000) }
            }
            try report(["ready": true])
            while let command = await Task.detached(operation: { readLine() }).value {
                if command == "count" { try report(["count": received]); continue }
                if command == "quit" { break }
                throw SystemAppleEventError.invalidInput
            }
        } else {
            guard args.count == 4, args[1] == "publisher", let pid = Int32(args[3]) else { exit(2) }
            let target = try SystemAppleEvent.target(processIdentifier: pid)
            let owner = Owner()
            let host = AppleEventCommandHost { call in try await owner.approve(call) }
            self.host = host
            func register() async throws {
                for (id, event, limit, timeout) in [("echo", "echo", 1024, UInt32(5_000)),
                    ("slow", "wait", 1024, UInt32(100)), ("large-reply", "huge", 64, UInt32(5_000))] {
                    try await host.register(AppleEventCommand(id: id, eventClass: "ExT1", eventID: event,
                        parameters: [.init(name: "text", keyword: "----", type: .string)], replyType: .string,
                        maxArgumentBytes: 128, maxReplyBytes: limit, timeoutMilliseconds: timeout), target: target)
                }
            }
            try await register()
            let service = try await host.makeService(identity: Identity(id: "fixture/apple-event", revision: "fixture-1")) { _ in }
            let peer = try PeerHost(ledgerPath: args[2])
            publication = try peer.publish(service)
            try report(["ready": true, "pid": getpid()])
            while let command = await Task.detached(operation: { readLine() }).value {
                switch command {
                case "request-consent":
                    let status = await Task.detached {
                        let address = NSAppleEventDescriptor(processIdentifier: target.processIdentifier)
                        return AEDeterminePermissionToAutomateTarget(address.aeDesc, 0x45785431, 0x6563686F, true)
                    }.value
                    guard status == noErr else { throw SystemAppleEventError.denied }
                case "approve-once": await owner.arm()
                case "replace": try await register()
                case "unregister":
                    for name in ["echo", "slow", "large-reply"] { await host.unregister(command: name) }
                case "quit":
                    await host.close()
                    try publication?.withdraw()
                    try report(["command": command])
                    NSApplication.shared.terminate(nil)
                    return
                default: throw SystemAppleEventError.invalidInput
                }
                try report(["command": command])
            }
            await host.close()
            try publication?.withdraw()
        }
        NSApplication.shared.terminate(nil)
    }

    @objc private func receive(_ event: NSAppleEventDescriptor, reply: NSAppleEventDescriptor) {
        received += 1
        try? writeState()
        let kind = event.attributeDescriptor(forKeyword: keyEventIDAttr)?.typeCodeValue
        if kind == code("wait") { Thread.sleep(forTimeInterval: 0.4) }
        let text = kind == code("huge") ? String(repeating: "x", count: 256)
            : "reply:" + (event.paramDescriptor(forKeyword: keyDirectObject)?.stringValue ?? "")
        reply.setParam(NSAppleEventDescriptor(string: text), forKeyword: keyDirectObject)
    }

    private func code(_ value: String) -> OSType { value.utf8.reduce(0) { $0 << 8 | OSType($1) } }
}

@main
struct AppleEventFixture {
    @MainActor static func main() {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        let delegate = Application()
        app.delegate = delegate
        withExtendedLifetime(delegate) { app.run() }
    }
}
