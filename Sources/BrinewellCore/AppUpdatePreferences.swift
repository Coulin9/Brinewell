import Foundation

/// Persists app-level update preferences in UserDefaults so they stay independent
/// of VM hardware settings in `configuration.json` and remain editable while the VM runs.
public struct AppUpdatePreferences: @unchecked Sendable {
    public static let defaultCheckInterval: TimeInterval = 24 * 60 * 60

    private static let autoCheckKey = "AppUpdate.AutomaticallyChecksForUpdates"
    private static let lastCheckDateKey = "AppUpdate.LastCheckDate"
    private static let skippedVersionKey = "AppUpdate.SkippedVersion"

    private let defaults: UserDefaults
    public let checkInterval: TimeInterval

    public init(defaults: UserDefaults = .standard, checkInterval: TimeInterval = Self.defaultCheckInterval) {
        self.defaults = defaults
        self.checkInterval = checkInterval
    }

    public var automaticallyChecksForUpdates: Bool {
        get {
            if defaults.object(forKey: Self.autoCheckKey) == nil { return true }
            return defaults.bool(forKey: Self.autoCheckKey)
        }
        nonmutating set {
            defaults.set(newValue, forKey: Self.autoCheckKey)
        }
    }

    public var lastCheckDate: Date? {
        get { defaults.object(forKey: Self.lastCheckDateKey) as? Date }
        nonmutating set {
            if let newValue {
                defaults.set(newValue, forKey: Self.lastCheckDateKey)
            } else {
                defaults.removeObject(forKey: Self.lastCheckDateKey)
            }
        }
    }

    public var skippedVersion: String? {
        get { defaults.string(forKey: Self.skippedVersionKey) }
        nonmutating set {
            if let newValue, !newValue.isEmpty {
                defaults.set(newValue, forKey: Self.skippedVersionKey)
            } else {
                defaults.removeObject(forKey: Self.skippedVersionKey)
            }
        }
    }

    public func isSkipped(_ version: AppVersion) -> Bool {
        guard let skipped = skippedVersion else { return false }
        return skipped == version.displayString || skipped == version.shortVersionString
    }

    public func skip(_ version: AppVersion) {
        skippedVersion = version.displayString
    }

    public func shouldPerformAutomaticCheck(now: Date = Date()) -> Bool {
        guard automaticallyChecksForUpdates else { return false }
        guard let lastCheckDate else { return true }
        return now.timeIntervalSince(lastCheckDate) >= checkInterval
    }
}

/// Result record written by `brinewell-updater` so the relaunched app can confirm
/// completion or surface swap failures cleanly.
public struct AppUpdateInstallResult: Codable, Sendable, Equatable {
    public enum Status: String, Codable, Sendable {
        case succeeded
        case failed
    }

    public let status: Status
    public let targetVersion: String
    public let targetBuild: Int
    public let message: String?
    public let timestamp: Date

    public init(
        status: Status,
        targetVersion: String,
        targetBuild: Int,
        message: String? = nil,
        timestamp: Date = Date()
    ) {
        self.status = status
        self.targetVersion = targetVersion
        self.targetBuild = targetBuild
        self.message = message
        self.timestamp = timestamp
    }

    public static var defaultCacheDirectory: URL {
        FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Caches/Brinewell/Updates", isDirectory: true)
    }

    public static var defaultResultFileURL: URL {
        defaultCacheDirectory.appendingPathComponent("last-update-result.json")
    }

    public static var defaultHelperLogURL: URL {
        defaultCacheDirectory.appendingPathComponent("last-update.log")
    }

    public func write(to url: URL = defaultResultFileURL) throws {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true,
            attributes: [.posixPermissions: 0o700]
        )
        let encoder = JSONEncoder()
        encoder.dateEncodingStrategy = .iso8601
        let data = try encoder.encode(self)
        try data.write(to: url, options: .atomic)
    }

    public static func consume(at url: URL = defaultResultFileURL) -> AppUpdateInstallResult? {
        guard let data = try? Data(contentsOf: url) else { return nil }
        try? FileManager.default.removeItem(at: url)
        let decoder = JSONDecoder()
        decoder.dateDecodingStrategy = .iso8601
        return try? decoder.decode(AppUpdateInstallResult.self, from: data)
    }
}
