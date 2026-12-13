import Foundation
import InstallerCore

struct DownloadedRelease: Sendable {
    let bundle: ResolvedReleaseBundle
    let archiveData: Data
    let sha256Hex: String
}

final class ReleaseDownloader: Sendable {
    private let session: URLSession

    init(session: URLSession = .shared) {
        self.session = session
    }

    func fetchLatestBundle() async throws -> ResolvedReleaseBundle {
        var req = URLRequest(url: ReleaseVerifier.latestReleaseAPIURL)
        req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        req.setValue("EntryNav2-CarPlay-iOS-Installer", forHTTPHeaderField: "User-Agent")

        let (data, response) = try await session.data(for: req)
        if let http = response as? HTTPURLResponse, !(200...299).contains(http.statusCode) {
            throw URLError(.badServerResponse)
        }
        let release = try JSONDecoder().decode(GitHubRelease.self, from: data)
        return try ReleaseVerifier.resolveBundle(from: release)
    }

    func downloadAndVerify(_ bundle: ResolvedReleaseBundle) async throws -> DownloadedRelease {
        try ReleaseVerifier.validateDownloadURL(bundle.checksumsAsset.browserDownloadURL)
        try ReleaseVerifier.validateDownloadURL(bundle.archiveAsset.browserDownloadURL)

        let (sumsData, sumsResp) = try await session.data(from: bundle.checksumsAsset.browserDownloadURL)
        if let http = sumsResp as? HTTPURLResponse, !(200...299).contains(http.statusCode) {
            throw URLError(.badServerResponse)
        }
        guard let sumsText = String(data: sumsData, encoding: .utf8) else {
            throw ReleaseError.checksumNotFound(bundle.archiveAsset.name)
        }

        let (archiveData, archiveResp) = try await session.data(from: bundle.archiveAsset.browserDownloadURL)
        if let http = archiveResp as? HTTPURLResponse, !(200...299).contains(http.statusCode) {
            throw URLError(.badServerResponse)
        }

        try ReleaseVerifier.verifyArchive(
            data: archiveData,
            assetName: bundle.archiveAsset.name,
            sha256SumsText: sumsText
        )

        return DownloadedRelease(
            bundle: bundle,
            archiveData: archiveData,
            sha256Hex: ReleaseVerifier.sha256Hex(of: archiveData)
        )
    }
}
