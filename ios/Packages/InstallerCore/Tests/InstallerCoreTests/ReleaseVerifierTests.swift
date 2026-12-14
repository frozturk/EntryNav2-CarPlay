import Foundation
import Testing
@testable import InstallerCore

@Suite("Release Verifier")
struct ReleaseVerifierTests {
    @Test func resolveBundleAndVerifyValidSHA256() throws {
        let payload = Data("fake-tarball-content".utf8)
        let hash = ReleaseVerifier.sha256Hex(of: payload)
        let archiveName = "entrynav2-carplay-v0.3.1-armhf.tar.gz"
        let sums = "\(hash)  \(archiveName)\n"

        let release = GitHubRelease(
            tagName: "v0.3.1",
            name: "v0.3.1",
            prerelease: false,
            htmlURL: URL(string: "https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/tag/v0.3.1")!,
            assets: [
                GitHubReleaseAsset(
                    name: archiveName,
                    browserDownloadURL: URL(string: "https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/download/v0.3.1/\(archiveName)")!,
                    size: payload.count
                ),
                GitHubReleaseAsset(
                    name: "SHA256SUMS",
                    browserDownloadURL: URL(string: "https://github.com/oguzkarcan/EntryNav2-CarPlay/releases/download/v0.3.1/SHA256SUMS")!,
                    size: sums.utf8.count
                )
            ]
        )

        let bundle = try ReleaseVerifier.resolveBundle(from: release)
        #expect(bundle.tagName == "v0.3.1")
        try ReleaseVerifier.verifyArchive(data: payload, assetName: archiveName, sha256SumsText: sums)
    }

    @Test func checksumMismatchThrows() {
        let payload = Data("tampered-bytes".utf8)
        let wrongHash = String(repeating: "a", count: 64)
        let sums = "\(wrongHash)  entrynav2-carplay-v0.3.1-armhf.tar.gz\n"

        #expect(throws: ReleaseError.self) {
            try ReleaseVerifier.verifyArchive(
                data: payload,
                assetName: "entrynav2-carplay-v0.3.1-armhf.tar.gz",
                sha256SumsText: sums
            )
        }
    }

    @Test func rejectsPathTraversalAndUntrustedHosts() {
        #expect(throws: ReleaseError.self) { try ReleaseVerifier.validateAssetFilename("../evil.tar.gz") }
        #expect(throws: ReleaseError.self) { try ReleaseVerifier.validateAssetFilename("sub/dir.tar.gz") }
        #expect(throws: ReleaseError.self) { try ReleaseVerifier.validateAssetFilename("bad\\name.tar.gz") }
        #expect(throws: ReleaseError.self) { try ReleaseVerifier.validateDownloadURL(URL(string: "http://github.com/file")!) }
        #expect(throws: ReleaseError.self) { try ReleaseVerifier.validateDownloadURL(URL(string: "https://evil.example.com/file")!) }
    }
}
