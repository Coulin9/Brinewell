import Darwin
import Foundation

public enum ShaderCacheBackend: String, CaseIterable, Codable, Sendable, Identifiable {
    case d3dmetal
    case mullion
    case kosmickrisp

    public var id: String { rawValue }

    public var displayName: String {
        switch self {
        case .d3dmetal: "D3DMetal"
        case .mullion: "Mullion"
        case .kosmickrisp: "KosmicKrisp"
        }
    }
}

public struct ShaderCacheEntry: Equatable, Sendable, Identifiable {
    public let id: String
    public let backend: ShaderCacheBackend
    public let gameKey: String
    public let displayName: String
    public let steamAppId: String?
    public let d3dmProgName: String?
    public let sizeBytes: UInt64
    public let updatedAt: Date?
    public let paths: [URL]

    public init(
        backend: ShaderCacheBackend,
        gameKey: String,
        displayName: String,
        steamAppId: String?,
        d3dmProgName: String?,
        sizeBytes: UInt64,
        updatedAt: Date?,
        paths: [URL]
    ) {
        self.id = "\(backend.rawValue)/\(gameKey)"
        self.backend = backend
        self.gameKey = gameKey
        self.displayName = displayName
        self.steamAppId = steamAppId
        self.d3dmProgName = d3dmProgName
        self.sizeBytes = sizeBytes
        self.updatedAt = updatedAt
        self.paths = paths
    }
}

public struct ShaderCacheSummary: Equatable, Sendable {
    public let entries: [ShaderCacheEntry]
    public let bytesByBackend: [ShaderCacheBackend: UInt64]
    public let legacyBytes: UInt64
    public let legacyPaths: [URL]

    public var totalBytes: UInt64 {
        bytesByBackend.values.reduce(0, +)
    }

    public static let empty = ShaderCacheSummary(
        entries: [],
        bytesByBackend: [:],
        legacyBytes: 0,
        legacyPaths: []
    )
}

public struct ShaderCacheManager: Sendable {
    private struct CacheMeta: Decodable {
        let schemaVersion: Int?
        let backend: String?
        let gameKey: String?
        let displayName: String?
        let executable: String?
        let steamAppId: String?
        let d3dmProgName: String?
        let updatedAt: Double?
    }

    public let userCacheURL: URL

    public init(userCacheURL: URL? = nil) {
        self.userCacheURL = (userCacheURL ?? Self.darwinUserCacheURL()).standardizedFileURL
    }

    public var unifiedRootURL: URL {
        userCacheURL.appendingPathComponent("brinewell-shader-cache", isDirectory: true)
    }

    public static func darwinUserCacheURL() -> URL {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        let len = confstr(_CS_DARWIN_USER_CACHE_DIR, &buffer, buffer.count)
        if len > 1, len <= buffer.count {
            let path = String(decoding: buffer.prefix { $0 != 0 }.map { UInt8(bitPattern: $0) }, as: UTF8.self)
            if !path.isEmpty {
                return URL(fileURLWithPath: path, isDirectory: true).standardizedFileURL
            }
        }
        return FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first
            ?? URL(fileURLWithPath: NSTemporaryDirectory(), isDirectory: true)
    }

    public func scan() -> ShaderCacheSummary {
        let fm = FileManager.default
        var entries: [ShaderCacheEntry] = []
        var bytesByBackend: [ShaderCacheBackend: UInt64] = [:]
        for backend in ShaderCacheBackend.allCases {
            bytesByBackend[backend] = 0
            let backendDir = unifiedRootURL.appendingPathComponent(backend.rawValue, isDirectory: true)
            guard let children = try? fm.contentsOfDirectory(
                at: backendDir,
                includingPropertiesForKeys: [.isDirectoryKey, .isSymbolicLinkKey, .contentModificationDateKey],
                options: [.skipsHiddenFiles]
            ) else { continue }

            for dir in children {
                guard Self.isOwnedRealDirectory(dir) else { continue }
                let gameKey = dir.lastPathComponent
                guard Self.isSafeSingleComponent(gameKey) else { continue }

                let meta = Self.readMeta(in: dir)
                let displayName = Self.nonEmpty(meta?.displayName)
                    ?? Self.nonEmpty(meta?.executable)
                    ?? gameKey

                var paths = [dir]
                var size = Self.directorySize(dir)
                var resolvedD3DMProg: String?

                if backend == .d3dmetal {
                    let candidateProg = Self.nonEmpty(meta?.d3dmProgName) ?? "bw-\(gameKey)"
                    if candidateProg.hasPrefix("bw-"), Self.isSafeSingleComponent(candidateProg) {
                        resolvedD3DMProg = candidateProg
                        let d3dmDir = userCacheURL
                            .appendingPathComponent("d3dm", isDirectory: true)
                            .appendingPathComponent(candidateProg, isDirectory: true)
                        if Self.isOwnedRealDirectory(d3dmDir) {
                            paths.append(d3dmDir)
                            size &+= Self.directorySize(d3dmDir)
                        }
                    }
                }

                let updatedAt: Date?
                if let ts = meta?.updatedAt, ts > 0 {
                    updatedAt = Date(timeIntervalSince1970: ts)
                } else {
                    updatedAt = (try? dir.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate
                }

                entries.append(ShaderCacheEntry(
                    backend: backend,
                    gameKey: gameKey,
                    displayName: displayName,
                    steamAppId: Self.nonEmpty(meta?.steamAppId),
                    d3dmProgName: resolvedD3DMProg,
                    sizeBytes: size,
                    updatedAt: updatedAt,
                    paths: paths
                ))
                bytesByBackend[backend, default: 0] &+= size
            }
        }

        entries.sort {
            if $0.sizeBytes != $1.sizeBytes { return $0.sizeBytes > $1.sizeBytes }
            return $0.displayName.localizedCaseInsensitiveCompare($1.displayName) == .orderedAscending
        }

        let (legacyPaths, legacyBytes) = scanLegacyAndLeaked()
        return ShaderCacheSummary(
            entries: entries,
            bytesByBackend: bytesByBackend,
            legacyBytes: legacyBytes,
            legacyPaths: legacyPaths
        )
    }

    public func clearEntry(_ entry: ShaderCacheEntry) throws {
        let fm = FileManager.default
        let backendDir = unifiedRootURL.appendingPathComponent(entry.backend.rawValue, isDirectory: true)
        let d3dmRoot = userCacheURL.appendingPathComponent("d3dm", isDirectory: true)
        for url in entry.paths {
            let std = url.standardizedFileURL
            let allowedUnified = Self.isDirectChild(std, of: backendDir)
            let allowedD3DM = entry.backend == .d3dmetal
                && Self.isDirectChild(std, of: d3dmRoot)
                && std.lastPathComponent.hasPrefix("bw-")
            guard allowedUnified || allowedD3DM else { continue }
            guard Self.isOwnedRealDirectory(std) else { continue }
            try fm.removeItem(at: std)
        }
    }

    public func clearBackend(_ backend: ShaderCacheBackend) throws {
        let summary = scan()
        for entry in summary.entries where entry.backend == backend {
            try clearEntry(entry)
        }
        let backendDir = unifiedRootURL.appendingPathComponent(backend.rawValue, isDirectory: true)
        if Self.isOwnedRealDirectory(backendDir) {
            try? FileManager.default.removeItem(at: backendDir)
        }
    }

    public func clearAll() throws {
        for backend in ShaderCacheBackend.allCases {
            try clearBackend(backend)
        }
    }

    @discardableResult
    public func cleanLegacyAndStaleCaches() throws -> UInt64 {
        let (paths, bytes) = scanLegacyAndLeaked()
        let fm = FileManager.default
        for path in paths {
            guard Self.isOwnedRealDirectory(path) else { continue }
            try? fm.removeItem(at: path)
        }
        return bytes
    }

    /// Safely removes stale `gpuarchiver-*` temporary directories left behind by Metal.
    @discardableResult
    public func pruneStaleGPUArchiverFolders(minimumAge: TimeInterval = 300) -> Int {
        let fm = FileManager.default
        let now = Date()
        var candidateParents: [URL] = [
            userCacheURL.appendingPathComponent("com.apple.gpuarchiver", isDirectory: true),
        ]
        for backend in ShaderCacheBackend.allCases {
            let backendDir = unifiedRootURL.appendingPathComponent(backend.rawValue, isDirectory: true)
            if let games = try? fm.contentsOfDirectory(at: backendDir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) {
                for game in games where Self.isOwnedRealDirectory(game) {
                    let metalDir = game.appendingPathComponent("metal", isDirectory: true)
                    if Self.isOwnedRealDirectory(metalDir) {
                        candidateParents.append(metalDir)
                    }
                }
            }
        }

        var removed = 0
        for parent in candidateParents {
            guard Self.isOwnedRealDirectory(parent) else { continue }
            guard let items = try? fm.contentsOfDirectory(at: parent, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else {
                continue
            }
            for item in items {
                guard item.lastPathComponent.hasPrefix("gpuarchiver-") else { continue }
                guard Self.isOwnedRealDirectory(item) else { continue }
                if minimumAge > 0, let mtime = Self.directoryMTime(item),
                   now.timeIntervalSince(mtime) < minimumAge {
                    continue
                }
                if (try? fm.removeItem(at: item)) != nil {
                    removed += 1
                }
            }
        }
        return removed
    }

    private func scanLegacyAndLeaked() -> ([URL], UInt64) {
        let fm = FileManager.default
        var urls: [URL] = []
        var total: UInt64 = 0

        let staticLegacy: [URL] = [
            userCacheURL.appendingPathComponent("brinewell-metal", isDirectory: true),
            userCacheURL.appendingPathComponent("appledeck-metal", isDirectory: true),
            userCacheURL.appendingPathComponent("mullion", isDirectory: true),
            userCacheURL.appendingPathComponent("d3dm", isDirectory: true)
                .appendingPathComponent("virgl_render_server", isDirectory: true),
        ]
        for url in staticLegacy where Self.isOwnedRealDirectory(url) {
            let sz = Self.directorySize(url)
            if sz > 0 || Self.hasContents(url) {
                urls.append(url)
                total &+= sz
            }
        }

        let gpuArchiverRoot = userCacheURL.appendingPathComponent("com.apple.gpuarchiver", isDirectory: true)
        if Self.isOwnedRealDirectory(gpuArchiverRoot),
           let items = try? fm.contentsOfDirectory(at: gpuArchiverRoot, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) {
            for item in items where item.lastPathComponent.hasPrefix("gpuarchiver-") && Self.isOwnedRealDirectory(item) {
                urls.append(item)
                total &+= Self.directorySize(item)
            }
        }

        return (urls, total)
    }

    private static func readMeta(in directory: URL) -> CacheMeta? {
        let metaURL = directory.appendingPathComponent("meta.json", isDirectory: false)
        guard let data = try? Data(contentsOf: metaURL) else { return nil }
        return try? JSONDecoder().decode(CacheMeta.self, from: data)
    }

    private static func nonEmpty(_ value: String?) -> String? {
        guard let value, !value.isEmpty else { return nil }
        return value
    }

    private static func isSafeSingleComponent(_ name: String) -> Bool {
        guard !name.isEmpty, name != ".", name != "..",
              !name.contains("/"), !name.contains("\\"), !name.contains("\0") else {
            return false
        }
        return true
    }

    private static func isDirectChild(_ child: URL, of parent: URL) -> Bool {
        let stdChild = child.standardizedFileURL
        let stdParent = parent.standardizedFileURL
        return stdChild.deletingLastPathComponent().path == stdParent.path
            && isSafeSingleComponent(stdChild.lastPathComponent)
    }

    private static func isOwnedRealDirectory(_ url: URL) -> Bool {
        var st = stat()
        guard lstat(url.path, &st) == 0 else { return false }
        return (st.st_mode & S_IFMT) == S_IFDIR && st.st_uid == geteuid()
    }

    private static func directoryMTime(_ url: URL) -> Date? {
        var st = stat()
        guard lstat(url.path, &st) == 0 else { return nil }
        return Date(timeIntervalSince1970: TimeInterval(st.st_mtimespec.tv_sec))
    }

    private static func hasContents(_ url: URL) -> Bool {
        guard let items = try? FileManager.default.contentsOfDirectory(atPath: url.path) else {
            return false
        }
        return !items.isEmpty
    }

    private static func directorySize(_ root: URL) -> UInt64 {
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: root,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey, .totalFileAllocatedSizeKey, .fileSizeKey],
            options: []
        ) else { return 0 }
        var total: UInt64 = 0
        for case let fileURL as URL in enumerator {
            guard let values = try? fileURL.resourceValues(
                forKeys: [.isRegularFileKey, .isSymbolicLinkKey, .totalFileAllocatedSizeKey, .fileSizeKey]
            ) else { continue }
            if values.isSymbolicLink == true { continue }
            guard values.isRegularFile == true else { continue }
            let size = values.totalFileAllocatedSize ?? values.fileSize ?? 0
            if size > 0 { total &+= UInt64(size) }
        }
        return total
    }
}
