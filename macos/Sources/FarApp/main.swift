import AppKit
import SwiftTerm
import FarTouchBar
import Darwin

@MainActor
final class FunctionKeyCell: NSButtonCell {
    override func drawTitle(_ title: NSAttributedString, withFrame frame: NSRect, in controlView: NSView) -> NSRect {
        // The rounded bezel's default title frame is positioned for a single line.
        let bounds = controlView.bounds
        let height = ceil(title.size().height)
        let rect = NSRect(x: bounds.minX + 2, y: floor(bounds.midY - height / 2),
                          width: bounds.width - 4, height: height)
        title.draw(in: rect)
        return rect
    }
}

@MainActor
final class FarTerminal: LocalProcessTerminalView, NSTouchBarDelegate {
    let groupID = NSTouchBarItem.Identifier("org.farmanager.native.functions")
    var labels: Labels?
    var modifierRow = -1
    var buttons: [NSButton] = []
    var smokeModifiers: NSEvent.ModifierFlags?

    func currentRow() -> Int {
        let flags = smokeModifiers ?? NSEvent.modifierFlags
        return (flags.contains(.shift) ? 1 : 0) | (flags.contains(.option) ? 2 : 0) | (flags.contains(.control) ? 4 : 0)
    }
    override func makeTouchBar() -> NSTouchBar? {
        let bar = NSTouchBar()
        bar.delegate = self
        bar.defaultItemIdentifiers = [groupID]
        bar.principalItemIdentifier = groupID
        return bar
    }
    func touchBar(_ touchBar: NSTouchBar, makeItemForIdentifier identifier: NSTouchBarItem.Identifier) -> NSTouchBarItem? {
        guard identifier == groupID else { return nil }
        let item = NSCustomTouchBarItem(identifier: identifier)
        if buttons.isEmpty {
            buttons = (1...12).map { number in
                let button = NSButton(frame: .zero)
                button.cell = FunctionKeyCell(textCell: "F\(number)")
                button.setButtonType(.momentaryPushIn)
                button.target = self
                button.action = #selector(press(_:))
                button.tag = number
                button.bezelStyle = .rounded
                button.font = .systemFont(ofSize: 9)
                button.cell?.wraps = true
                button.cell?.usesSingleLineMode = false
                button.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
                button.widthAnchor.constraint(equalToConstant: 56).isActive = true
                button.setAccessibilityLabel("F\(number)")
                return button
            }
        }
        let stack = NSStackView(views: buttons)
        stack.orientation = .horizontal
        stack.spacing = 1
        item.view = stack
        refresh(force: true)
        return item
    }
    func refresh(force: Bool = false) {
        let row = currentRow()
        guard force || row != modifierRow else { return }
        modifierRow = row
        let modifiers = (row & 4 != 0 ? "⌃" : "") + (row & 2 != 0 ? "⌥" : "") + (row & 1 != 0 ? "⇧" : "")
        for button in buttons {
            let caption = labels?.rows[row][button.tag - 1] ?? ""
            let title = NSMutableAttributedString(string: "\(modifiers)F\(button.tag)\n", attributes: [.font: NSFont.systemFont(ofSize: 9, weight: .semibold)])
            title.append(NSAttributedString(string: caption, attributes: [.font: NSFont.systemFont(ofSize: 9)]))
            let paragraph = NSMutableParagraphStyle()
            paragraph.alignment = .center
            paragraph.lineBreakMode = .byTruncatingTail
            title.addAttribute(.paragraphStyle, value: paragraph, range: NSRange(location: 0, length: title.length))
            button.attributedTitle = title
            button.setAccessibilityLabel("\(modifiers)F\(button.tag) \(caption)")
        }
    }
    @objc func press(_ sender: NSButton) {
        guard (1...12).contains(sender.tag) else { return }
        refresh()
        // Captions are display-only. Never interpret them as commands or bytes.
        send(txt: FunctionKey.sequence(sender.tag, modifiers: currentRow()))
    }
}

@MainActor
final class App: NSObject, NSApplicationDelegate, LocalProcessTerminalViewDelegate {
    var window: NSWindow!
    var terminal: FarTerminal!
    var timer: Timer?
    var session: URL!
    var lastIdentity: String?
    let panelMenu = PanelMenu()
    let smoke = CommandLine.arguments.contains("--smoke-test")
    var stage = 0
    var ticks = 0
    var stageTicks = 0
    var createdName = "touchbar-created"
    var probe: FarTerminal?
    var probeExpected = Data()
    var probeSent = false
    var probePassed = false

    func flags(_ row: Int) -> NSEvent.ModifierFlags {
        var result: NSEvent.ModifierFlags = []
        if row & 1 != 0 { result.insert(.shift) }
        if row & 2 != 0 { result.insert(.option) }
        if row & 4 != 0 { result.insert(.control) }
        return result
    }
    func startDispatchProbe() {
        let view = FarTerminal(frame: NSRect(x: 0, y: 0, width: 800, height: 400))
        probe = view
        _ = view.touchBar(view.makeTouchBar()!, makeItemForIdentifier: view.groupID)
        for row in 0..<8 { for key in 1...12 {
            probeExpected.append(contentsOf: FunctionKey.sequence(key, modifiers: row).utf8)
        } }
        // Positional arguments carry paths; no paths or captions are interpolated as shell code.
        view.startProcess(executable: "/bin/sh", args: ["-c",
            "stty raw -echo; : > ready; dd bs=1 count=\(probeExpected.count) of=received 2>/dev/null",
            "dispatch-probe"], environment: ["PATH=/usr/bin:/bin", "TERM=xterm-256color"], currentDirectory: session.path)
    }
    func checkDispatchProbe() {
        guard let probe, !probePassed else { return }
        if !probeSent, FileManager.default.fileExists(atPath: session.appendingPathComponent("ready").path) {
            for row in 0..<8 {
                probe.smokeModifiers = flags(row)
                for button in probe.buttons { button.performClick(nil) }
            }
            probeSent = true
        }
        if let received = try? Data(contentsOf: session.appendingPathComponent("received")), received.count >= probeExpected.count {
            guard received == probeExpected else { finish(1, "PTY dispatch bytes differ from fixed function sequences"); return }
            probePassed = true
        }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        do { try launch() } catch { finish(1, "Launch failed: \(error)") }
    }
    func launch() throws {
        let fm = FileManager.default
        var template = Array((fm.temporaryDirectory.appendingPathComponent("FarApp.XXXXXX").path).utf8CString)
        guard let path = mkdtemp(&template) else { throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno)) }
        session = URL(fileURLWithPath: String(cString: path), isDirectory: true)
        let binary = Bundle.main.bundleURL.appendingPathComponent("Contents/Resources/Far/Far")
        guard fm.isExecutableFile(atPath: binary.path) else { throw NSError(domain: "Missing bundled Far", code: 1) }
        window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1100, height: 700), styleMask: [.titled, .closable, .resizable, .miniaturizable], backing: .buffered, defer: false)
        window.title = "Far Manager"
        terminal = FarTerminal(frame: window.contentView!.bounds)
        terminal.autoresizingMask = [.width, .height]
        terminal.processDelegate = self
        window.contentView = terminal
        window.center()
        window.makeKeyAndOrderFront(nil)
        window.makeFirstResponder(terminal)
        NSApp.activate(ignoringOtherApps: true)
        var env = ProcessInfo.processInfo.environment
        env["TERM"] = "xterm-256color"
        env["FAR_NATIVE_MENU"] = "1"
        env["FAR_TOUCHBAR_FILE"] = session.appendingPathComponent("labels.tsv").path
        let home = fm.homeDirectoryForCurrentUser.path
        env["HOME"] = home
        var args: [String] = []
        if smoke {
            let fixture = session.appendingPathComponent("fixture")
            let profile = session.appendingPathComponent("profile")
            try fm.createDirectory(at: fixture, withIntermediateDirectories: true)
            try fm.createDirectory(at: profile, withIntermediateDirectories: true)
            try Data("Far.app fixture\n".utf8).write(to: fixture.appendingPathComponent("touchbar-panel-probe"))
            args = ["-s", profile.path, profile.path, fixture.path, fixture.path]
            env["HOME"] = session.path
            env["XDG_CONFIG_HOME"] = profile.path
            env["XDG_STATE_HOME"] = profile.path
            startDispatchProbe()
            terminal.smokeModifiers = []
            // Construct the exact production buttons even on Macs without Touch Bar hardware.
            _ = terminal.touchBar(terminal.makeTouchBar()!, makeItemForIdentifier: terminal.groupID)
        }
        terminal.startProcess(executable: binary.path, args: args, environment: env.map { "\($0.key)=\($0.value)" }, currentDirectory: smoke ? session.path : home)
        timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.poll() }
        }
        timer?.tolerance = 0.03
    }
    func poll() {
        panelMenu.refresh(session: session)
        let url = session.appendingPathComponent("labels.tsv")
        if let attributes = try? FileManager.default.attributesOfItem(atPath: url.path),
           let size = attributes[.size] as? NSNumber, size.intValue <= 131072 {
            let identity = "\(attributes[.systemFileNumber] ?? "")-\(attributes[.modificationDate] ?? "")-\(size)"
            if identity != lastIdentity, let data = try? Data(contentsOf: url), let labels = Labels(data: data) {
                lastIdentity = identity
                terminal.labels = labels
                terminal.refresh(force: true)
            }
        }
        // Polling also catches modifier release outside the window, without a keyDown event.
        terminal.refresh()
        if smoke { smokeStep() }
    }
    func smokeStep() {
        checkDispatchProbe()
        ticks += 1
        stageTicks += 1
        if ticks > 300 { finish(1, "Smoke timed out at stage \(stage): labels, panel output or dispatched F key did not produce the expected result"); return }
        let screen = terminal.terminalStateSnapshot().visibleRows.map(\.text).joined(separator: "\n")
        if stage == 0, panelMenu.active, probePassed, screen.contains("touchbar-panel-probe"), let labels = terminal.labels {
            for row in 0..<8 {
                terminal.smokeModifiers = flags(row)
                terminal.refresh()
                for button in terminal.buttons {
                    guard button.attributedTitle.string.contains("F\(button.tag)\n"), button.attributedTitle.string.hasSuffix(labels.rows[row][button.tag - 1]) else {
                        finish(1, "Incorrect modifier caption"); return
                    }
                }
            }
            terminal.smokeModifiers = []
            guard let main = NSApp.mainMenu, main.items.count >= 6,
                  let files = main.item(at: 2)?.submenu,
                  let index = files.items.firstIndex(where: { $0.tag & 0xffff == 0x105 }),
                  main.item(at: 1)?.submenu?.items.contains(where: { $0.state == .on }) == true else {
                finish(1, "Missing native menu or panel checkmarks"); return
            }
            files.performActionForItem(at: index)
            stage = 4; stageTicks = 0
        } else if stage == 4, !panelMenu.active {
            terminal.send(txt: "menu-created\r")
            stage = 5; stageTicks = 0
        } else if stage == 5, panelMenu.active, screen.contains("menu-created"),
                  FileManager.default.fileExists(atPath: session.appendingPathComponent("fixture/menu-created").path) {
            terminal.buttons[6].performClick(nil) // Actual F7 action -> PTY -> Far's mkdir dialog.
            stage = 1; stageTicks = 0
        } else if stage == 1, stageTicks == 10 {
            terminal.send(txt: createdName + "\r")
            stage = 2; stageTicks = 0
        } else if stage == 2, FileManager.default.fileExists(atPath: session.appendingPathComponent("fixture/\(createdName)").path), screen.contains(createdName) {
            terminal.buttons[9].performClick(nil) // Actual F10 action exits Far.
            stage = 3; stageTicks = 0
        } else if stage == 3, stageTicks == 10 {
            terminal.send(txt: "\r")
        }
    }
    func processTerminated(source: TerminalView, exitCode: Int32?) {
        finish(smoke && (stage != 3 || exitCode != 0) ? 1 : (exitCode ?? 1), smoke ? "Smoke \(stage == 3 && exitCode == 0 ? "PASS: 96 PTY dispatches, native menu mkdir, real panels, all caption rows, F7 mkdir and F10 exit" : "FAIL: premature process exit")" : "Far exited")
    }
    func processFailedToStart(source: TerminalView, error: LocalProcessError) { finish(1, "Far failed to start: \(error)") }
    func sizeChanged(source: LocalProcessTerminalView, newCols: Int, newRows: Int) {}
    func setTerminalTitle(source: LocalProcessTerminalView, title: String) { window.title = title }
    func hostCurrentDirectoryUpdate(source: TerminalView, directory: String?) {}
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
    func applicationWillTerminate(_ notification: Notification) { cleanup() }
    func cleanup() {
        timer?.invalidate()
        terminal?.terminate()
        probe?.terminate()
        if let session { try? FileManager.default.removeItem(at: session) }
    }
    func finish(_ code: Int32, _ message: String) {
        if smoke || code != 0 { fputs(message + "\n", stderr) }
        cleanup()
        Darwin.exit(code)
    }
}
MainActor.assumeIsolated {
let application = NSApplication.shared
let delegate = App()
application.setActivationPolicy(.regular)
application.delegate = delegate
let menu = NSMenu()
let root = NSMenuItem()
menu.addItem(root)
let appMenu = NSMenu()
appMenu.addItem(withTitle: "Quit Far", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
root.submenu = appMenu
application.mainMenu = menu
withExtendedLifetime(delegate) { application.run() }
}
