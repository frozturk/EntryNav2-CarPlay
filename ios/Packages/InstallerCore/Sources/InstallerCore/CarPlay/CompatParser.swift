import Foundation

public struct CompatReport: Equatable, Sendable {
    public let blocks: [String]
    public let warnings: [String]
    public let oks: [String]
    public let rawOutput: String

    public init(blocks: [String], warnings: [String], oks: [String], rawOutput: String) {
        self.blocks = blocks
        self.warnings = warnings
        self.oks = oks
        self.rawOutput = rawOutput
    }

    public var isBlocked: Bool {
        !blocks.isEmpty
    }
}

public enum CompatParser {
    public static func parse(_ output: String) -> CompatReport {
        var blocks: [String] = []
        var warnings: [String] = []
        var oks: [String] = []

        for rawLine in output.split(whereSeparator: \.isNewline) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            guard !line.isEmpty else { continue }
            let lower = line.lowercased()
            if containsMarker(lower, marker: "@block") {
                blocks.append(line)
            } else if containsMarker(lower, marker: "@warn") {
                warnings.append(line)
            } else if containsMarker(lower, marker: "@ok") {
                oks.append(line)
            }
        }

        return CompatReport(blocks: blocks, warnings: warnings, oks: oks, rawOutput: output)
    }

    private static func containsMarker(_ line: String, marker: String) -> Bool {
        guard let range = line.range(of: marker) else { return false }
        let beforeOK: Bool
        if range.lowerBound == line.startIndex {
            beforeOK = true
        } else {
            let prev = line[line.index(before: range.lowerBound)]
            beforeOK = !prev.isLetter && !prev.isNumber && prev != "_"
        }
        let afterOK: Bool
        if range.upperBound == line.endIndex {
            afterOK = true
        } else {
            let next = line[range.upperBound]
            afterOK = !next.isLetter && !next.isNumber && next != "_"
        }
        return beforeOK && afterOK
    }
}
