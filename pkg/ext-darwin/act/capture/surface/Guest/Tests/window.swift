// A window that test.py moves about, and that says what the mouse does to it. It takes the focus only when told to.
import AppKit

final class Told: NSWindow {
    override func sendEvent(_ event: NSEvent) {
        let names: [NSEvent.EventType: String] = [.leftMouseDown: "down", .leftMouseUp: "up", .leftMouseDragged: "drag", .rightMouseDown: "right-down",
                                                  .rightMouseUp: "right-up", .scrollWheel: "scroll"]
        if let name = names[event.type] {
            let at = event.locationInWindow
            print(name, Int(at.x.rounded()), Int((frame.height - at.y).rounded()))
        }
        if event.type != .leftMouseDown { super.sendEvent(event) }  // a press on the title bar would wait for its release here
    }
}
setvbuf(stdout, nil, _IOLBF, 0)

let app = NSApplication.shared
app.setActivationPolicy(.prohibited)  // else macOS gives it the focus as it starts
let window = Told(contentRect: NSRect(x: 200, y: 200, width: 160, height: 90), styleMask: [.titled, .miniaturizable], backing: .buffered, defer: false)
window.title = "ext surface test"
window.isReleasedWhenClosed = false
window.animationBehavior = .none  // else it grows as it opens, and each step is a move
DispatchQueue.global().async {
    while let line = readLine() {
        DispatchQueue.main.sync {
            switch line {
            case "open": window.orderFrontRegardless()
            case "move": window.setFrameOrigin(NSPoint(x: window.frame.origin.x + 40, y: window.frame.origin.y))
            case "focus":
                app.setActivationPolicy(.regular)
                app.activate(ignoringOtherApps: true)
                window.makeKeyAndOrderFront(nil)
            case "focus?": print("focus", app.isActive && window.isKeyWindow)
            case "hide": window.orderOut(nil)
            default: window.close()
            }
        }
    }
    exit(0)
}
app.run()
