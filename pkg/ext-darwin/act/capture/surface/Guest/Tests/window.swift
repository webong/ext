// A window that test.py moves about. It never takes the keyboard.
import AppKit

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let window = NSWindow(contentRect: NSRect(x: 200, y: 200, width: 160, height: 90), styleMask: [.titled, .miniaturizable], backing: .buffered, defer: false)
window.title = "ext surface test"
window.isReleasedWhenClosed = false
window.animationBehavior = .none  // else it grows as it opens, and each step is a move
DispatchQueue.global().async {
    while let line = readLine() {
        DispatchQueue.main.sync {
            switch line {
            case "open": window.orderFrontRegardless()
            case "move": window.setFrameOrigin(NSPoint(x: window.frame.origin.x + 40, y: window.frame.origin.y))
            case "hide": window.orderOut(nil)
            default: window.close()
            }
        }
    }
    exit(0)
}
app.run()
