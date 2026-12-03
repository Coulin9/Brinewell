import Darwin
import Foundation

public struct InstalledSteamGame: Codable, Equatable, Hashable, Identifiable, Sendable {
    public var id: UInt32 { appID }
    public let appID: UInt32
    public let name: String

    public init(appID: UInt32, name: String) {
        self.appID = appID
        self.name = name
    }
}

public struct InstalledGamesSnapshot: Codable, Equatable, Sendable {
    public let syncedAt: Date
    public let games: [InstalledSteamGame]
    public let knownNames: [String: String]

    public init(syncedAt: Date, games: [InstalledSteamGame], knownNames: [String: String] = [:]) {
        self.syncedAt = syncedAt
        self.games = games
        self.knownNames = knownNames
    }

    public func name(for appID: UInt32) -> String? {
        if let installed = games.first(where: { $0.appID == appID }) {
            return installed.name
        }
        return knownNames[String(appID)]
    }
}

public enum GameGraphicsBackendCodec {
    public static func decodeDictionary(
        from raw: [String: GraphicsBackend],
        codingPath: [CodingKey] = []
    ) throws -> [UInt32: GraphicsBackend] {
        var result: [UInt32: GraphicsBackend] = [:]
        result.reserveCapacity(raw.count)
        for (key, backend) in raw {
            guard !key.isEmpty,
                  key.utf8.allSatisfy({ (48...57).contains($0) }),
                  let appID = UInt32(key),
                  appID > 0,
                  String(appID) == key else {
                throw DecodingError.dataCorrupted(
                    DecodingError.Context(
                        codingPath: codingPath,
                        debugDescription: "Invalid Steam AppID in gameGraphicsBackends: \(key)"
                    )
                )
            }
            result[appID] = backend
        }
        return result
    }

    public static func encodeDictionary(_ overrides: [UInt32: GraphicsBackend]) -> [String: GraphicsBackend] {
        var raw: [String: GraphicsBackend] = [:]
        raw.reserveCapacity(overrides.count)
        for (appID, backend) in overrides where appID > 0 {
            raw[String(appID)] = backend
        }
        return raw
    }

    public static func encodeJSONData(_ overrides: [UInt32: GraphicsBackend]) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        return try encoder.encode(encodeDictionary(overrides))
    }

    public static func decodeJSONData(_ data: Data) throws -> [UInt32: GraphicsBackend] {
        let raw = try JSONDecoder().decode([String: GraphicsBackend].self, from: data)
        return try decodeDictionary(from: raw)
    }

    /// Atomically writes an owner-only JSON snapshot for runtime startup and reboot handoff.
    public static func write(_ overrides: [UInt32: GraphicsBackend], to url: URL) throws {
        let data = try encodeJSONData(overrides)
        let directory = url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let temporary = directory.appendingPathComponent(".\(url.lastPathComponent)-\(UUID().uuidString).tmp")
        try writePrivateConfiguration(data, to: temporary)
        defer { try? FileManager.default.removeItem(at: temporary) }
        guard rename(temporary.path, url.path) == 0 else { throw CocoaError(.fileWriteUnknown) }
    }
}

public struct InstalledGamesStore: Sendable {
    private struct Document: Codable {
        var schemaVersion: Int
        var disks: [String: InstalledGamesSnapshot]
    }

    private static let maximumKnownNames = 2000
    public let url: URL

    public init(url: URL) {
        self.url = url
    }

    public static func defaultURL() throws -> URL {
        try ConfigurationStore.applicationSupportDirectory
            .appendingPathComponent("installed-games.json")
    }

    public static func diskKey(forPath path: String) -> String {
        URL(fileURLWithPath: path).resolvingSymlinksInPath().path
    }

    public func load(forDiskPath path: String) -> InstalledGamesSnapshot? {
        guard !path.isEmpty else { return nil }
        return readDocument().disks[Self.diskKey(forPath: path)]
    }

    @discardableResult
    public func save(
        games: [InstalledSteamGame],
        syncedAt: Date = Date(),
        forDiskPath path: String,
        preservingOverrides overrideAppIDs: Set<UInt32> = []
    ) throws -> InstalledGamesSnapshot {
        let key = Self.diskKey(forPath: path)
        var document = readDocument()
        let previousNames = document.disks[key]?.knownNames ?? [:]
        var knownNames = previousNames
        for game in games where game.appID > 0 && !game.name.isEmpty {
            knownNames[String(game.appID)] = game.name
        }
        if knownNames.count > Self.maximumKnownNames {
            let protectedKeys = Set(games.map { String($0.appID) })
                .union(overrideAppIDs.map { String($0) })
            var trimmed: [String: String] = [:]
            for k in protectedKeys {
                if let name = knownNames[k] { trimmed[k] = name }
            }
            for k in knownNames.keys.sorted() where trimmed.count < Self.maximumKnownNames {
                if trimmed[k] == nil, let name = knownNames[k] {
                    trimmed[k] = name
                }
            }
            knownNames = trimmed
        }
        let sortedGames = games.sorted {
            let order = $0.name.localizedCaseInsensitiveCompare($1.name)
            if order != .orderedSame { return order == .orderedAscending }
            return $0.appID < $1.appID
        }
        let snapshot = InstalledGamesSnapshot(syncedAt: syncedAt, games: sortedGames, knownNames: knownNames)
        document.disks[key] = snapshot
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let data = try encoder.encode(document)
        let directory = url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let temporary = directory.appendingPathComponent(".installed-games-\(UUID().uuidString).json")
        try writePrivateConfiguration(data, to: temporary)
        defer { try? FileManager.default.removeItem(at: temporary) }
        guard rename(temporary.path, url.path) == 0 else { throw CocoaError(.fileWriteUnknown) }
        return snapshot
    }

    private func readDocument() -> Document {
        guard let data = try? Data(contentsOf: url),
              let decoded = try? JSONDecoder().decode(Document.self, from: data),
              decoded.schemaVersion == 1 else {
            return Document(schemaVersion: 1, disks: [:])
        }
        return decoded
    }
}
