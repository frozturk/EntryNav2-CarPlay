import CryptoKit
import Foundation

public struct GitHubReleaseAsset: Equatable, Sendable, Codable {
    public let name: String
    public let browserDownloadURL: URL
    public let size: Int

    enum CodingKeys: String, CodingKey {
        case name
        case browserDownloadURL = "browser_download_url"
        case size
    }

    public init(name: String, browserDownloadURL: URL, size: Int) {
        self.name = name
        self.browserDownloadURL = browserDownloadURL
        self.size = size
    }
}

public struct GitHubRelease: Equatable, Sendable, Codable {
    public let tagName: String
    public let name: String
    public let prerelease: Bool
    public let htmlURL: URL
    public let assets: [GitHubReleaseAsset]

    enum CodingKeys: String, CodingKey {
        case tagName = "tag_name"
        case name
        case prerelease
        case htmlURL = "html_url"
        case assets
    }

    public init(
        tagName: String,
        name: String,
        prerelease: Bool,
        htmlURL: URL,
        assets: [GitHubReleaseAsset]
    ) {
        self.tagName = tagName
        self.name = name
        self.prerelease = prerelease
        self.htmlURL = htmlURL
        self.assets = assets
    }
}

public struct ResolvedReleaseBundle: Equatable, Sendable {
    public let tagName: String
    public let archiveAsset: GitHubReleaseAsset
    public let checksumsAsset: GitHubReleaseAsset

    public init(
        tagName: String,
        archiveAsset: GitHubReleaseAsset,
        checksumsAsset: GitHubReleaseAsset
    ) {
        self.tagName = tagName
        self.archiveAsset = archiveAsset
        self.checksumsAsset = checksumsAsset
    }
}

public enum ReleaseError: Error, Equatable, LocalizedError, Sendable {
    case missingArchiveAsset
    case missingChecksumsAsset
    case unsafeAssetName(String)
    case checksumNotFound(String)
    case checksumMismatch(expected: String, actual: String)
    case invalidReleaseURL(String)

    public var errorDescription: String? {
        switch self {
        case .missingArchiveAsset:
            return "Release does not contain an entrynav2-carplay-*-armhf.tar.gz archive."
        case .missingChecksumsAsset:
            return "Release does not contain a SHA256SUMS file."
        case .unsafeAssetName(let name):
            return "Refused unsafe asset filename: \(name)"
        case .checksumNotFound(let name):
            return "SHA256SUMS does not contain an entry for \(name)."
        case .checksumMismatch(let expected, let actual):
            return "SHA-256 verification failed. Expected \(expected), got \(actual)."
        case .invalidReleaseURL(let url):
            return "Refused untrusted release download URL: \(url)"
        }
    }
}

public enum ReleaseVerifier {
    public static let repoOwner = "oguzkarcan"
    public static let repoName = "EntryNav2-CarPlay"
    public static let latestReleaseAPIURL = URL(
        string: "https://api.github.com/repos/\(repoOwner)/\(repoName)/releases/latest"
    )!

    /// Validates that a GitHub asset name is a safe single path component without traversal.
    public static func validateAssetFilename(_ name: String) throws {
        guard !name.isEmpty,
              !name.contains("/"),
              !name.contains("\\"),
              !name.contains(".."),
              name != "." else {
            throw ReleaseError.unsafeAssetName(name)
        }
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "._-"))
        guard name.unicodeScalars.allSatisfy({ allowed.contains($0) }) else {
            throw ReleaseError.unsafeAssetName(name)
        }
    }

    /// Validates that download URLs stay on HTTPS GitHub hosts.
    public static func validateDownloadURL(_ url: URL) throws {
        guard url.scheme?.lowercased() == "https",
              let host = url.host?.lowercased(),
              host == "github.com" ||
                host.hasSuffix(".github.com") ||
                host == "objects.githubusercontent.com" ||
                host.hasSuffix(".githubusercontent.com") else {
            throw ReleaseError.invalidReleaseURL(url.absoluteString)
        }
    }

    public static func resolveBundle(from release: GitHubRelease) throws -> ResolvedReleaseBundle {
        guard let archive = release.assets.first(where: {
            $0.name.hasPrefix("entrynav2-carplay-") && $0.name.hasSuffix("-armhf.tar.gz")
        }) else {
            throw ReleaseError.missingArchiveAsset
        }
        guard let checksums = release.assets.first(where: { $0.name == "SHA256SUMS" }) else {
            throw ReleaseError.missingChecksumsAsset
        }

        try validateAssetFilename(archive.name)
        try validateAssetFilename(checksums.name)
        try validateDownloadURL(archive.browserDownloadURL)
        try validateDownloadURL(checksums.browserDownloadURL)

        return ResolvedReleaseBundle(
            tagName: release.tagName,
            archiveAsset: archive,
            checksumsAsset: checksums
        )
    }

    /// Parses standard `sha256sum` format (`<64 hex>  <filename>` or `<64 hex> *<filename>`).
    public static func parseSHA256SUMS(_ content: String) -> [String: String] {
        var result: [String: String] = [:]
        for rawLine in content.split(whereSeparator: \.isNewline) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            guard !line.isEmpty, !line.hasPrefix("#") else { continue }
            let parts = line.split(maxSplits: 1, omittingEmptySubsequences: true, whereSeparator: { $0 == " " || $0 == "\t" })
            guard parts.count == 2 else { continue }
            let hash = parts[0].lowercased()
            guard hash.count == 64,
                  hash.allSatisfy({ ("0"..."9").contains($0) || ("a"..."f").contains($0) }) else {
                continue
            }
            var filename = String(parts[1]).trimmingCharacters(in: .whitespaces)
            if filename.hasPrefix("*") {
                filename.removeFirst()
            }
            if filename.hasPrefix("./") {
                filename.removeFirst(2)
            }
            result[filename] = hash
        }
        return result
    }

    public static func sha256Hex(of data: Data) -> String {
        let digest = SHA256.hash(data: data)
        return digest.map { String(format: "%02x", $0) }.joined()
    }

    public static func verifyArchive(data: Data, assetName: String, sha256SumsText: String) throws {
        let map = parseSHA256SUMS(sha256SumsText)
        guard let expected = map[assetName] else {
            throw ReleaseError.checksumNotFound(assetName)
        }
        let actual = sha256Hex(of: data)
        guard actual == expected else {
            throw ReleaseError.checksumMismatch(expected: expected, actual: actual)
        }
    }
}
