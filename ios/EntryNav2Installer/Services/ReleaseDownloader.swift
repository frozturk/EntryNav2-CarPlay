import Foundation
import InstallerCore

struct DownloadedRelease: Sendable {
    let bundle: ResolvedReleaseBundle
    let archiveData: Data
    let sha256Hex: String
}

private final class GitHubRedirectGuardDelegate: NSObject, URLSessionTaskDelegate, Sendable {
    func urlSession(
        _ session: URLSession,
        task: URLSessionTask,
        willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest
    ) async -> URLRequest? {
        guard let targetURL = request.url else { return nil }
        do {
            try ReleaseVerifier.validateDownloadURL(targetURL)
            return request
        } catch {
            return nil
        }
    }
}

final class ReleaseDownloader: Sendable {
    static let maxChecksumsBytes = 64 * 1024
    static let maxArchiveBytes = 64 * 1024 * 1024

    private let session: URLSession
    private let redirectDelegate = GitHubRedirectGuardDelegate()

    init() {
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 30
        config.timeoutIntervalForResource = 120
        self.session = URLSession(configuration: config, delegate: redirectDelegate, delegateQueue: nil)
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
        let sumsData = try await downloadBounded(
            from: bundle.checksumsAsset.browserDownloadURL,
            maxBytes: Self.maxChecksumsBytes
        )
        guard let sumsText = String(data: sumsData, encoding: .utf8) else {
            throw ReleaseError.checksumNotFound(bundle.archiveAsset.name)
        }

        let archiveData = try await downloadBounded(
            from: bundle.archiveAsset.browserDownloadURL,
            maxBytes: Self.maxArchiveBytes
        )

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

    private func downloadBounded(from url: URL, maxBytes: Int) async throws -> Data {
        try ReleaseVerifier.validateDownloadURL(url)
        let (bytes, response) = try await session.bytes(from: url)
        guard let http = response as? HTTPURLResponse, (200...299).contains(http.statusCode) else {
            throw URLError(.badServerResponse)
        }
        if let finalURL = response.url {
            try ReleaseVerifier.validateDownloadURL(finalURL)
        }
        if response.expectedContentLength > Int64(maxBytes) {
            throw URLError(.dataLengthExceedsMaximum)
        }

        var data = Data()
        if response.expectedContentLength > 0 {
            data.reserveCapacity(Int(response.expectedContentLength))
        }
        for try await byte in bytes {
            if data.count >= maxBytes {
                throw URLError(.dataLengthExceedsMaximum)
            }
            data.append(byte)
        }
        return data
    }
}
