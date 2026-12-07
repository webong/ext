// The two-window AppKit app the live click test (LiveClickTests) drives; issue 277.
// scripts/surface-click-darwin.sh builds it into a signed app bundle and launches it through
// LaunchServices. Each window draws a red marker at a different place and counts the mouse-down
// events its view receives and those that land on its marker. The app writes its state as JSON to
// the path in EXT_SURFACE_LIVE_STATE and answers two distributed notifications:
// ext.surface.live.focus (object "A" or "B": activate the app and make that window key) and
// ext.surface.live.reset (zero the counters).
import AppKit

let statePath = ProcessInfo.processInfo.environment["EXT_SURFACE_LIVE_STATE"] ?? CommandLine.arguments.dropFirst().first ?? ""
let markers = ["A": NSRect(x: 40, y: 30, width: 36, height: 36), "B": NSRect(x: 140, y: 100, width: 36, height: 36)]
var views: [String: Marker] = [:]
var windows: [String: NSWindow] = [:]
var unrouted = 0

func write() {
    let height = NSScreen.screens.first?.frame.maxY ?? 0
    var state: [String: Any] = ["pid": Int(getpid()), "active": NSApp.isActive, "unrouted": unrouted]
    var entries: [String: Any] = [:]
    for (name, window) in windows {
        let frame = window.frame
        let view = views[name]!
        entries[name] = [
            "number": window.windowNumber,
            "key": window.isKeyWindow,
            "bounds": ["x": Int(frame.minX), "y": Int(height - frame.maxY), "width": Int(frame.width), "height": Int(frame.height)],
            "downs": view.downs,
            "hits": view.hits,
        ]
    }
    state["windows"] = entries
    guard let data = try? JSONSerialization.data(withJSONObject: state, options: [.sortedKeys]) else { return }
    try? data.write(to: URL(fileURLWithPath: statePath), options: .atomic)
}

final class Marker: NSView {
    let name: String
    var downs = 0
    var hits = 0

    init(_ name: String) {
        self.name = name
        super.init(frame: .zero)
    }

    required init?(coder: NSCoder) { fatalError("unused") }

    override func mouseDown(with event: NSEvent) {
        downs += 1
        if markers[name]!.contains(convert(event.locationInWindow, from: nil)) { hits += 1 }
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
    func applicationDidFinishLaunching(_ notification: Notification) {
        for (index, name) in ["A", "B"].enumerated() {
            let window = NSWindow(contentRect: NSRect(x: 200 + index * 320, y: 300, width: 230, height: 179),
                                  styleMask: [.titled], backing: .buffered, defer: false)
            window.title = "Ext surface live \(name)"
            window.collectionBehavior = [.canJoinAllSpaces]
            window.isReleasedWhenClosed = false
            let view = Marker(name)
            window.contentView = view
            views[name] = view
            windows[name] = window
            window.makeKeyAndOrderFront(nil)
        }
        NSEvent.addLocalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown]) { event in
            if event.windowNumber == 0 { unrouted += 1 }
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
                view.downs = 0
                view.hits = 0
            }
            unrouted = 0
            write()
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
