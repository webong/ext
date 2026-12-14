// The two-window AppKit app the live click test (LiveClickTests) drives; issue 277.
// scripts/surface-click-darwin.sh builds it into a signed app bundle and launches it through
// LaunchServices. Each window draws a red marker at a different place. Its view counts the pointer
// events it receives by kind (down, up, moved, dragged, scroll), those that land on its marker
// (hit), and the window-local point, from the window's top-left corner, of the last of each kind
// and of the last 64 moves: the real cursor moves the first responder sees arrive there too. The app writes its state as JSON to
// the path in EXT_SURFACE_LIVE_STATE and answers two distributed notifications:
// ext.surface.live.focus (object "A" or "B": activate the app and make that window key) and
// ext.surface.live.reset (zero the counters). In Accessibility mode it also exposes editable
// fields and buttons and accepts fixture-specific commands to focus, replace a button or close.
import AppKit

let statePath = ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_STATE"] ?? CommandLine.arguments.dropFirst().first ?? ""
let accessibilityMode = ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_ACCESSIBILITY"] == "1"
let markers = ["A": NSRect(x: 40, y: 30, width: 36, height: 36), "B": NSRect(x: 140, y: 100, width: 36, height: 36)]
var views: [String: Marker] = [:]
var windows: [String: NSWindow] = [:]
var unrouted = 0
var pointerEvents: [[String: Int]] = []
var focusAfterDownSender: Int?
var focusAfterDownWindow: Int?

func recordPointer(_ event: NSEvent, responder: NSWindow? = nil) {
    let source = event.cgEvent?.getIntegerValueField(.eventSourceUnixProcessID) ?? 0
    var record = ["kind": Int(event.type.rawValue), "window": event.windowNumber, "source": Int(source),
                  "keyWindow": NSApp.keyWindow?.windowNumber ?? 0]
    if let responder { record["responder"] = responder.windowNumber }
    pointerEvents = Array((pointerEvents + [record]).suffix(64))
}

func write() {
    let height = NSScreen.screens.first?.frame.maxY ?? 0
    var state: [String: Any] = ["pid": Int(getpid()), "active": NSApp.isActive, "unrouted": unrouted, "pointerEvents": pointerEvents]
    state["focusAfterDownArmed"] = focusAfterDownSender != nil
    state["focusAfterDownWindow"] = focusAfterDownWindow
    var entries: [String: Any] = [:]
    for (name, window) in windows {
        let frame = window.frame
        let view = views[name]!
        entries[name] = [
            "number": window.windowNumber,
            "key": window.isKeyWindow,
            "bounds": ["x": Int(frame.minX), "y": Int(height - frame.maxY), "width": Int(frame.width), "height": Int(frame.height)],
            "downs": view.counts["down", default: 0],
            "hits": view.counts["hit", default: 0],
            "counts": view.counts,
            "points": view.points,
            "moves": view.moves,
            "buttonGeneration": view.buttonGeneration,
            "keys": view.keys,
        ]
    }
    state["windows"] = entries
    guard let data = try? JSONSerialization.data(withJSONObject: state, options: [.sortedKeys]) else { return }
    try? data.write(to: URL(fileURLWithPath: statePath), options: .atomic)
}

final class Marker: NSView {
    let name: String
    var counts: [String: Int] = [:]
    var points: [String: [Double]] = [:]
    var moves: [[Double]] = []
    var keys: [String] = []
    var buttonGeneration = 0
    private var button: NSButton?

    init(_ name: String) {
        self.name = name
        super.init(frame: .zero)
        if accessibilityMode {
            let field = NSTextField(string: "Initial \(name)")
            field.frame = NSRect(x: 14, y: 138, width: 150, height: 22)
            field.isEditable = true
            field.setAccessibilityIdentifier("fixture.field.\(name)")
            addSubview(field)
            replaceButton()
        }
    }

    required init?(coder: NSCoder) { fatalError("unused") }

    // AppKit sends mouseMoved to the window's first responder.
    override var acceptsFirstResponder: Bool { true }

    func replaceButton() {
        let replacement = NSButton(title: "Press \(name)", target: self, action: #selector(press))
        replacement.frame = NSRect(x: 14, y: 105, width: 100, height: 26)
        replacement.setAccessibilityIdentifier("fixture.button.\(name)")
        if let button {
            replaceSubview(button, with: replacement)
        } else {
            addSubview(replacement)
        }
        button = replacement
        buttonGeneration += 1
    }

    @objc private func press() {
        counts["press", default: 0] += 1
        write()
    }

    private func record(_ kind: String, _ event: NSEvent) {
        counts[kind, default: 0] += 1
        if kind == "down", markers[name]!.contains(convert(event.locationInWindow, from: nil)) {
            counts["hit", default: 0] += 1
        }
        let height = window?.frame.height ?? 0
        points[kind] = [event.locationInWindow.x, height - event.locationInWindow.y]
        if kind == "moved" { moves = Array((moves + [points[kind]!]).suffix(64)) }
        recordPointer(event, responder: window)
        write()
    }

    override func mouseDown(with event: NSEvent) { buttonDown("down", event) }
    override func rightMouseDown(with event: NSEvent) { buttonDown("rightDown", event) }
    override func otherMouseDown(with event: NSEvent) { buttonDown("otherDown", event) }
    override func rightMouseUp(with event: NSEvent) { record("rightUp", event) }
    override func otherMouseUp(with event: NSEvent) { record("otherUp", event) }

    private func buttonDown(_ kind: String, _ event: NSEvent) {
        record(kind, event)
        guard name == "A", let sender = focusAfterDownSender,
              event.cgEvent?.getIntegerValueField(.eventSourceUnixProcessID) == Int64(sender),
              let control = windows["B"] else { return }
        focusAfterDownSender = nil
        // The selected view has received down. Switch focus before AppKit consumes the rest of the gesture.
        control.makeKey()
        focusAfterDownWindow = NSApp.keyWindow?.windowNumber
        write()
    }
    override func mouseUp(with event: NSEvent) { record("up", event) }
    override func mouseDragged(with event: NSEvent) { record("dragged", event) }
    override func mouseMoved(with event: NSEvent) { record("moved", event) }
    override func scrollWheel(with event: NSEvent) { record("scroll", event) }
    override func keyDown(with event: NSEvent) {
        keys.append(event.characters ?? "")
        write()
    }

    override func draw(_ dirtyRect: NSRect) {
        NSColor.white.setFill()
        bounds.fill()
        NSColor(srgbRed: 1, green: 0, blue: 0, alpha: 1).setFill()
        markers[name]!.fill()
    }
}

final class Delegate: NSObject, NSApplicationDelegate {
    func applicationDidBecomeActive(_ notification: Notification) { write() }
    func applicationDidResignActive(_ notification: Notification) { write() }

    func applicationDidFinishLaunching(_ notification: Notification) {
        for (index, name) in ["A", "B"].enumerated() {
            let x = accessibilityMode ? 200 : 200 + index * 320
            let window = NSWindow(contentRect: NSRect(x: x, y: 300, width: 230, height: 179),
                                  styleMask: [.titled], backing: .buffered, defer: false)
            if name == "B", ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_DISPLAY_CONTROL"] == "1", NSScreen.screens.count > 1 {
                let screen = NSScreen.screens[1].visibleFrame
                window.setFrameOrigin(NSPoint(x: screen.minX + 20, y: screen.minY + 20))
            }
            window.title = "Ext surface live \(name)"
            window.collectionBehavior = [.canJoinAllSpaces]
            window.isReleasedWhenClosed = false
            window.acceptsMouseMovedEvents = true
            let view = Marker(name)
            window.contentView = view
            window.makeFirstResponder(view)
            views[name] = view
            windows[name] = window
            window.makeKeyAndOrderFront(nil)
        }
        NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown,
                                                  .leftMouseUp, .rightMouseUp, .otherMouseUp,
                                                  .leftMouseDragged, .mouseMoved, .scrollWheel, .keyDown, .keyUp]) { event in
            if event.windowNumber == 0 { unrouted += 1 }
            if event.type != .keyDown && event.type != .keyUp {
                recordPointer(event)
            }
            write()
            return event
        }
        let center = DistributedNotificationCenter.default()
        center.addObserver(forName: .init("ext.surface.live.focus"), object: nil, queue: .main) { note in
            guard let name = note.object as? String, let window = windows[name] else { return }
            NSApp.activate(ignoringOtherApps: true)
            window.makeKeyAndOrderFront(nil)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { write() }
        }
        center.addObserver(forName: .init("ext.surface.live.reset"), object: nil, queue: .main) { _ in
            for view in views.values {
                view.counts = [:]
                view.points = [:]
                view.moves = []
                view.keys = []
            }
            unrouted = 0
            pointerEvents = []
            focusAfterDownSender = nil
            focusAfterDownWindow = nil
            write()
        }
        center.addObserver(forName: .init("ext.surface.live.focusAfterDown"), object: statePath, queue: .main) { note in
            focusAfterDownSender = note.userInfo?["sender"] as? Int
            write()
        }
        if accessibilityMode {
            center.addObserver(forName: .init("ext.surface.live.accessibility.command"), object: statePath, queue: .main) { note in
                guard let name = note.userInfo?["window"] as? String, let window = windows[name] else { return }
                switch note.userInfo?["command"] as? String {
                case "focus":
                    window.makeKeyAndOrderFront(nil)
                case "replace":
                    views[name]?.replaceButton()
                case "close":
                    window.close()
                    windows.removeValue(forKey: name)
                    views.removeValue(forKey: name)
                case "quit":
                    NSApp.terminate(nil)
                default:
                    return
                }
                write()
            }
        }
        NSApp.activate(ignoringOtherApps: true)
        write()
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
let delegate = Delegate()
app.delegate = delegate
app.run()
