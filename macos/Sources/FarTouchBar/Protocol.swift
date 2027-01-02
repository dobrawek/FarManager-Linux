import Foundation

public struct Labels: Equatable {
    public let rows: [[String]]
    public init?(data: Data) {
        guard data.count <= 131072, let text = String(data: data, encoding: .utf8) else { return nil }
        var lines = text.components(separatedBy: "\n")
        if lines.last == "" { lines.removeLast() }
        guard lines.count == 8 else { return nil }
        let rows = lines.map { $0.components(separatedBy: "\t") }
        guard rows.allSatisfy({ $0.count == 12 && $0.allSatisfy { label in
            label.count <= 256 && !label.unicodeScalars.contains { CharacterSet.controlCharacters.contains($0) }
        } }) else { return nil }
        self.rows = rows
    }
}

public enum FunctionKey {
    // Row bits are also xterm's modifier bits: Shift=1, Alt=2, Ctrl=4.
    public static func sequence(_ number: Int, modifiers: Int) -> String {
        precondition((1...12).contains(number) && (0...7).contains(modifiers))
        if number <= 4 {
            let suffix = ["P", "Q", "R", "S"][number - 1]
            return modifiers == 0 ? "\u{1b}O\(suffix)" : "\u{1b}[1;\(modifiers + 1)\(suffix)"
        }
        let code = [15, 17, 18, 19, 20, 21, 23, 24][number - 5]
        return "\u{1b}[\(code)" + (modifiers == 0 ? "" : ";\(modifiers + 1)") + "~"
    }
}
