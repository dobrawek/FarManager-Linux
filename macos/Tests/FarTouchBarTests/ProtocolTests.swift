import XCTest
@testable import FarTouchBar
final class ProtocolTests: XCTestCase {
    func table() -> String {
        (0..<8).map { row in (1...12).map { "\(row):\($0) Żółć 日本語" }.joined(separator: "\t") }.joined(separator: "\n")
    }
    func testRowsAndLocalization() {
        for suffix in ["", "\n"] {
            let labels = Labels(data: Data((table() + suffix).utf8))!
            for row in 0..<8 { for key in 1...12 {
                XCTAssertEqual(labels.rows[row][key - 1], "\(row):\(key) Żółć 日本語")
            } }
        }
        XCTAssertNotNil(Labels(data: Data(Array(repeating: Array(repeating: "", count: 12).joined(separator: "\t"), count: 8).joined(separator: "\n").utf8)))
    }
    func testMalformedAndUnsafeLabels() {
        for text in ["", table() + "\n\n", table().replacingOccurrences(of: "\t", with: " "), table() + "\t", table().replacingOccurrences(of: "Żółć", with: "\u{1b}[21~")] {
            XCTAssertNil(Labels(data: Data(text.utf8)))
        }
        XCTAssertNil(Labels(data: Data([0xff])))
        XCTAssertNil(Labels(data: Data(repeating: 65, count: 131073)))
    }
    func testAll96FixedSequences() {
        let plain = ["\u{1b}OP", "\u{1b}OQ", "\u{1b}OR", "\u{1b}OS", "\u{1b}[15~", "\u{1b}[17~", "\u{1b}[18~", "\u{1b}[19~", "\u{1b}[20~", "\u{1b}[21~", "\u{1b}[23~", "\u{1b}[24~"]
        var all = Set<String>()
        for key in 1...12 {
            XCTAssertEqual(FunctionKey.sequence(key, modifiers: 0), plain[key - 1])
            for row in 0..<8 {
                let code = FunctionKey.sequence(key, modifiers: row)
                XCTAssertTrue(all.insert(code).inserted)
                if row > 0 {
                    let expected = key <= 4 ? "\u{1b}[1;\(row + 1)\(plain[key - 1].last!)" : String(plain[key - 1].dropLast()) + ";\(row + 1)~"
                    XCTAssertEqual(code, expected)
                }
            }
        }
        XCTAssertEqual(all.count, 96)
    }
}
