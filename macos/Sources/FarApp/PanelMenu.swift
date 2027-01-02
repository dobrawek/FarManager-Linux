import AppKit
import Darwin

/// The titles and shortcut hints are display-only. Only a numeric selection goes back to Far.
@MainActor
final class PanelMenu: NSObject {
    private var roots: [NSMenuItem] = []
    private var lastFile: UInt64?
    private var pipe: URL?
    private(set) var active = false

    func refresh(session: URL) {
        let url = session.appendingPathComponent("menu.tsv")
        guard let info = try? FileManager.default.attributesOfItem(atPath: url.path),
              let inode = (info[.systemFileNumber] as? NSNumber)?.uint64Value, inode != lastFile,
              let size = info[.size] as? NSNumber, size.intValue <= 131072,
              let data = try? Data(contentsOf: url), data.count <= 131072,
              let text = String(data: data, encoding: .utf8), let main = NSApp.mainMenu else { return }
        lastFile = inode
        active = false
        for root in roots { root.submenu?.items.forEach { $0.isEnabled = false } }
        if text == "0\n" { return }

        guard let newline = text.firstIndex(of: "\n"),
              let generation = UInt16(text[..<newline]), (1...65534).contains(generation) else { return }
        let groups = text[text.index(after: newline)...].components(separatedBy: "\n\n")
        guard groups.count == 6, groups.last == "" else { return }

        var replacements: [NSMenuItem] = []
        for (group, section) in groups.dropLast().enumerated() {
            let lines = section.components(separatedBy: "\n")
            guard let title = lines.first, !title.isEmpty, lines.count > 1 else { return }
            let root = NSMenuItem(title: title, action: nil, keyEquivalent: "")
            let menu = NSMenu(title: title)
            menu.autoenablesItems = false
            root.submenu = menu
            for line in lines.dropFirst() {
                if line == "-" { menu.addItem(.separator()); continue }
                let fields = line.components(separatedBy: "\t")
                guard fields.count == 5, let row = UInt8(fields[0]) else { return }
                let item = menu.addItem(withTitle: fields[3], action: #selector(selectItem(_:)), keyEquivalent: "")
                item.target = self
                item.tag = (Int(generation) << 16) | (group << 8) | Int(row)
                item.state = fields[2] == "1" ? .on : .off
                item.isEnabled = fields[1] == "1"
                if !fields[4].isEmpty {
                    let label = NSMutableAttributedString(string: fields[3])
                    label.append(NSAttributedString(string: "    " + fields[4], attributes: [
                        .foregroundColor: NSColor.secondaryLabelColor, .font: NSFont.menuFont(ofSize: 11)
                    ]))
                    item.attributedTitle = label
                }
            }
            replacements.append(root)
        }
        for root in roots { main.removeItem(root) }
        roots = replacements
        for (index, root) in roots.enumerated() { main.insertItem(root, at: index + 1) }
        pipe = session.appendingPathComponent("menu.pipe")
        active = true
    }

    @objc private func selectItem(_ item: NSMenuItem) {
        guard active, item.isEnabled, let pipe else { return }
        let fd = open(pipe.path, O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW)
        guard fd >= 0 else { NSSound.beep(); return }
        defer { close(fd) }
        var info = stat()
        guard fstat(fd, &info) == 0, (info.st_mode & S_IFMT) == S_IFIFO,
              fcntl(fd, F_SETNOSIGPIPE, 1) != -1 else { NSSound.beep(); return }
        var command = UInt32(item.tag).littleEndian
        if write(fd, &command, MemoryLayout<UInt32>.size) != MemoryLayout<UInt32>.size { NSSound.beep() }
    }
}
