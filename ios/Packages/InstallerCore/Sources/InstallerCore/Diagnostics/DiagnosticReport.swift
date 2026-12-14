import Foundation

public struct DiagnosticReport: Equatable, Sendable {
    public let generatedAt: Date
    public let headUnitVersion: String
    public let killSwitchActive: Bool
    public let redactedConfig: String
    public let redactedAppLog: String
    public let redactedServiceLog: String

    public init(
        generatedAt: Date = Date(),
        headUnitVersion: String,
        killSwitchActive: Bool,
        redactedConfig: String,
        redactedAppLog: String,
        redactedServiceLog: String
    ) {
        self.generatedAt = generatedAt
        self.headUnitVersion = headUnitVersion
        self.killSwitchActive = killSwitchActive
        self.redactedConfig = redactedConfig
        self.redactedAppLog = redactedAppLog
        self.redactedServiceLog = redactedServiceLog
    }

    public func formattedMarkdown() -> String {
        let formatter = ISO8601DateFormatter()
        let timestamp = formatter.string(from: generatedAt)
        return """
        # EntryNav2-CarPlay Diagnostic Report (Redacted)

        - Generated: \(timestamp)
        - Head Unit `/etc/version`: \(headUnitVersion)
        - Kill Switch: \(killSwitchActive ? "ACTIVE" : "INACTIVE")

        ## carplay.conf
        ```ini
        \(redactedConfig.isEmpty ? "(missing or empty)" : redactedConfig)
        ```

        ## /var/local/data/CarPlay/app.log
        ```
        \(redactedAppLog.isEmpty ? "(missing or empty)" : redactedAppLog)
        ```

        ## /tmp/entry-carplay-service.log
        ```
        \(redactedServiceLog.isEmpty ? "(missing or empty)" : redactedServiceLog)
        ```
        """
    }

    public static func collect(from client: any SSHClientProtocol) async throws -> DiagnosticReport {
        let versionRes = try await client.execute(CarPlayCommands.headUnitVersion)
        let version = LogRedactor.redact(versionRes.stdout.trimmingCharacters(in: .whitespacesAndNewlines))

        let ksRes = try await client.execute(CarPlayCommands.checkKillSwitchStatus)
        let ksActive = ksRes.stdout.trimmingCharacters(in: .whitespacesAndNewlines) == "ACTIVE"

        let configRaw = (try? await client.download(remotePath: CarPlayCommands.remoteConfigPath))
            .flatMap { String(data: $0, encoding: .utf8) } ?? ""
        let appLogRaw = (try? await client.download(remotePath: CarPlayCommands.remoteAppLogPath))
            .flatMap { String(data: $0, encoding: .utf8) } ?? ""
        let svcLogRaw = (try? await client.download(remotePath: CarPlayCommands.remoteServiceLogPath))
            .flatMap { String(data: $0, encoding: .utf8) } ?? ""

        return DiagnosticReport(
            headUnitVersion: version.isEmpty ? "unknown" : version,
            killSwitchActive: ksActive,
            redactedConfig: LogRedactor.redact(configRaw),
            redactedAppLog: LogRedactor.redact(appLogRaw),
            redactedServiceLog: LogRedactor.redact(svcLogRaw)
        )
    }
}
