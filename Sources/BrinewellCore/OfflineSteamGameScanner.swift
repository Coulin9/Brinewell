import Darwin
import Foundation

public struct OfflineGamesScanResult: Equatable, Sendable {
    public let games: [InstalledSteamGame]
    public let diskNeedsRecovery: Bool
    public let inaccessibleLibraries: [String]

    public init(games: [InstalledSteamGame], diskNeedsRecovery: Bool = false, inaccessibleLibraries: [String] = []) {
        self.games = games
        self.diskNeedsRecovery = diskNeedsRecovery
        self.inaccessibleLibraries = inaccessibleLibraries
    }
}

public enum OfflineSteamGameScannerError: LocalizedError, Sendable {
    case diskInUse
    case unreadableDisk
    case unsupportedFilesystem

    public var errorDescription: String? {
        switch self {
        case .diskInUse:
            return String(localized: "The SteamOS disk is in use. Shut down the virtual machine first.")
        case .unreadableDisk:
            return String(localized: "Could not read the SteamOS disk image.")
        case .unsupportedFilesystem:
            return String(localized: "Could not read the SteamOS home file system.")
        }
    }
}

public enum OfflineSteamGameScanner {
    private static let nonGameAppIDs: Set<UInt32> = [228_980, 1_161_040, 1_826_330]
    private static let maximumManifestBytes = 1_048_576
    private static let maximumCompatLogBytes = 4_194_304
    private static let maximumLibraries = 32
    private static let maximumManifests = 5000

    /// Reads installed Steam games directly from a stopped SteamOS system disk image
    /// (ext4 `home` partition) and an optional host shared folder.
    public static func scan(
        diskImagePath: String,
        sharedFolder: VMSharedFolder? = nil
    ) throws -> OfflineGamesScanResult {
        let fd = open(diskImagePath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)
        guard fd >= 0 else { throw OfflineSteamGameScannerError.unreadableDisk }
        defer { close(fd) }
        guard flock(fd, LOCK_SH | LOCK_NB) == 0 else {
            if errno == EWOULDBLOCK || errno == EAGAIN {
                throw OfflineSteamGameScannerError.diskInUse
            }
            throw OfflineSteamGameScannerError.unreadableDisk
        }
        defer { flock(fd, LOCK_UN) }

        let bounds = try SteamOSDisk.homePartitionBounds(descriptor: fd)
        let ext4 = try Ext4Reader(descriptor: fd, partitionOffset: bounds.offset, partitionLength: bounds.length)
        return scan(ext4: ext4, sharedFolder: sharedFolder)
    }

    internal static func scan(
        ext4: Ext4Reader,
        sharedFolder: VMSharedFolder?
    ) -> OfflineGamesScanResult {
        let steamExt4Root = "/steamos/.local/share/Steam"
        let toolAppIDs = readRegisteredToolAppIDs(ext4: ext4, steamRoot: steamExt4Root)

        let guestLibraries = readGuestLibraryPaths(ext4: ext4, steamRoot: steamExt4Root)
        let resolvedSharePath = sharedFolder.flatMap { try? $0.resolvedPath() }
        let sharePrefixes: [String] = resolvedSharePath.map { resolved in
            let shareID = VMSharedFolder.shareIdentifier(forResolvedPath: resolved)
            return [
                "/run/media/bw-\(shareID.prefix(8))",
                "/run/media/brinewell-share-\(shareID)",
                "/run/brinewell/shared",
            ]
        } ?? []

        var ext4Libraries: [String] = [steamExt4Root]
        var seenExt4: Set<String> = [steamExt4Root]
        var hostLibraries: [URL] = []
        var seenHost: Set<String> = []
        var inaccessible: [String] = []

        func addExt4Library(_ path: String) {
            guard ext4Libraries.count + hostLibraries.count < maximumLibraries else { return }
            let normalized = normalizePOSIXPath(path)
            if seenExt4.insert(normalized).inserted {
                ext4Libraries.append(normalized)
            }
        }

        func addHostLibrary(_ url: URL) {
            guard ext4Libraries.count + hostLibraries.count < maximumLibraries else { return }
            let resolved = url.resolvingSymlinksInPath()
            if seenHost.insert(resolved.path).inserted {
                hostLibraries.append(resolved)
            }
        }

        for guestPath in guestLibraries {
            let normalized = normalizePOSIXPath(guestPath)
            if normalized == "/home" || normalized.hasPrefix("/home/") {
                let relative = normalized == "/home" ? "/" : String(normalized.dropFirst("/home".count))
                addExt4Library(relative)
            } else if let resolvedSharePath, let mapped = mapSharedGuestPath(normalized, prefixes: sharePrefixes, hostRoot: resolvedSharePath) {
                var isDirectory: ObjCBool = false
                if FileManager.default.fileExists(atPath: mapped.path, isDirectory: &isDirectory), isDirectory.boolValue {
                    addHostLibrary(mapped)
                } else {
                    inaccessible.append(guestPath)
                }
            } else {
                // Unmapped external or transient mount path.
                inaccessible.append(guestPath)
            }
        }

        // Also include an accessible Steam library in the configured shared folder
        // when Steam registered it under an earlier mount prefix or has initialized it.
        if let resolvedSharePath {
            let shareURL = URL(fileURLWithPath: resolvedSharePath, isDirectory: true)
            for candidate in [shareURL, shareURL.appendingPathComponent("SteamLibrary", isDirectory: true)] {
                let steamapps = candidate.appendingPathComponent("steamapps", isDirectory: true)
                let marker = candidate.appendingPathComponent("libraryfolder.vdf", isDirectory: false)
                var isDir: ObjCBool = false
                if FileManager.default.fileExists(atPath: steamapps.path, isDirectory: &isDir),
                   isDir.boolValue,
                   FileManager.default.fileExists(atPath: marker.path) {
                    addHostLibrary(candidate)
                }
            }
        } else if let sharedFolder {
            var isDir: ObjCBool = false
            if !FileManager.default.fileExists(atPath: sharedFolder.path, isDirectory: &isDir) || !isDir.boolValue {
                if !inaccessible.contains(sharedFolder.path) {
                    inaccessible.append(sharedFolder.path)
                }
            }
        }

        var games: [UInt32: String] = [:]
        var scanned = 0

        for library in ext4Libraries {
            scanExt4Library(library, ext4: ext4, toolAppIDs: toolAppIDs, games: &games, scanned: &scanned)
        }
        for library in hostLibraries {
            scanHostLibrary(library, toolAppIDs: toolAppIDs, games: &games, scanned: &scanned)
        }

        let sortedGames = games
            .map { InstalledSteamGame(appID: $0.key, name: $0.value) }
            .sorted {
                let order = $0.name.localizedCaseInsensitiveCompare($1.name)
                if order != .orderedSame { return order == .orderedAscending }
                return $0.appID < $1.appID
            }
        return OfflineGamesScanResult(
            games: sortedGames,
            diskNeedsRecovery: ext4.needsRecovery,
            inaccessibleLibraries: inaccessible
        )
    }

    private static func mapSharedGuestPath(_ guestPath: String, prefixes: [String], hostRoot: String) -> URL? {
        for prefix in prefixes {
            if guestPath == prefix {
                return URL(fileURLWithPath: hostRoot, isDirectory: true)
            }
            if guestPath.hasPrefix(prefix + "/") {
                let suffix = String(guestPath.dropFirst(prefix.count + 1))
                let components = suffix.split(separator: "/").map(String.init)
                guard !components.contains(".."), !components.contains(".") else { return nil }
                var url = URL(fileURLWithPath: hostRoot, isDirectory: true)
                for component in components {
                    url.appendPathComponent(component, isDirectory: true)
                }
                return url
            }
        }
        return nil
    }

    private static func normalizePOSIXPath(_ path: String) -> String {
        var components: [String] = []
        for part in path.split(separator: "/") {
            if part == "." || part.isEmpty { continue }
            if part == ".." {
                if !components.isEmpty { components.removeLast() }
            } else {
                components.append(String(part))
            }
        }
        return "/" + components.joined(separator: "/")
    }

    private static func readGuestLibraryPaths(ext4: Ext4Reader, steamRoot: String) -> [String] {
        for relative in ["config/libraryfolders.vdf", "steamapps/libraryfolders.vdf"] {
            if let data = ext4.readFile(at: "\(steamRoot)/\(relative)", maxBytes: maximumManifestBytes) {
                let text = String(decoding: data, as: UTF8.self)
                return vdfLibraryPaths(text)
            }
        }
        return []
    }

    private static func readRegisteredToolAppIDs(ext4: Ext4Reader, steamRoot: String) -> Set<UInt32> {
        guard let data = ext4.readFileTail(at: "\(steamRoot)/logs/compat_log.txt", maxTailBytes: maximumCompatLogBytes) else {
            return []
        }
        let text = String(decoding: data, as: UTF8.self)
        var tools: Set<UInt32> = []
        for rawLine in text.split(whereSeparator: \.isNewline) {
            guard let range = rawLine.range(of: "] ") else { continue }
            let message = rawLine[range.upperBound...].trimmingCharacters(in: CharacterSet(charactersIn: "\r"))
            if message.hasPrefix("Client version:") {
                tools.removeAll(keepingCapacity: true)
            } else if message.hasPrefix("Registering tool "),
                      let marker = message.range(of: ", AppID ") {
                let idText = String(message[marker.upperBound...])
                if let appID = parseCanonicalAppID(idText) {
                    tools.insert(appID)
                }
            }
        }
        return tools
    }

    private static func scanExt4Library(
        _ library: String,
        ext4: Ext4Reader,
        toolAppIDs: Set<UInt32>,
        games: inout [UInt32: String],
        scanned: inout Int
    ) {
        let steamapps = "\(library)/steamapps"
        guard let entries = ext4.listDirectory(at: steamapps) else { return }
        for entry in entries {
            guard scanned < maximumManifests else { break }
            guard let fileAppID = manifestAppID(fromFilename: entry.name) else { continue }
            scanned += 1
            guard !nonGameAppIDs.contains(fileAppID), !toolAppIDs.contains(fileAppID), games[fileAppID] == nil else {
                continue
            }
            guard let data = ext4.readRegularFile(inodeNumber: entry.inode, maxBytes: maximumManifestBytes) else {
                continue
            }
            guard let parsed = parseManifest(data, expectedAppID: fileAppID) else { continue }
            if let installDir = parsed.installDir {
                let base = "\(steamapps)/common/\(installDir)"
                if ext4.fileExists(at: "\(base)/toolmanifest.vdf")
                    || ext4.fileExists(at: "\(base)/compatibilitytool.vdf") {
                    continue
                }
            }
            games[fileAppID] = parsed.name
        }
    }

    private static func scanHostLibrary(
        _ library: URL,
        toolAppIDs: Set<UInt32>,
        games: inout [UInt32: String],
        scanned: inout Int
    ) {
        let steamapps = library.appendingPathComponent("steamapps", isDirectory: true)
        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: steamapps,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey],
            options: [.skipsHiddenFiles]
        ) else { return }
        for entry in entries {
            guard scanned < maximumManifests else { break }
            guard let fileAppID = manifestAppID(fromFilename: entry.lastPathComponent) else { continue }
            scanned += 1
            guard !nonGameAppIDs.contains(fileAppID), !toolAppIDs.contains(fileAppID), games[fileAppID] == nil else {
                continue
            }
            guard let data = readBoundedRegularHostFile(at: entry, maxBytes: maximumManifestBytes) else {
                continue
            }
            guard let parsed = parseManifest(data, expectedAppID: fileAppID) else { continue }
            if let installDir = parsed.installDir {
                let common = steamapps.appendingPathComponent("common", isDirectory: true)
                    .appendingPathComponent(installDir, isDirectory: true)
                if FileManager.default.fileExists(atPath: common.appendingPathComponent("toolmanifest.vdf").path)
                    || FileManager.default.fileExists(atPath: common.appendingPathComponent("compatibilitytool.vdf").path) {
                    continue
                }
            }
            games[fileAppID] = parsed.name
        }
    }

    private static func readBoundedRegularHostFile(at url: URL, maxBytes: Int) -> Data? {
        let fd = open(url.path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
        guard fd >= 0 else { return nil }
        let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var info = stat()
        guard fstat(fd, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG, info.st_size <= maxBytes else {
            return nil
        }
        guard let data = try? handle.read(upToCount: maxBytes + 1), data.count <= maxBytes else { return nil }
        return data
    }

    private struct ParsedManifest {
        let name: String
        let installDir: String?
    }

    private static func parseManifest(_ data: Data, expectedAppID: UInt32) -> ParsedManifest? {
        let text = String(decoding: data, as: UTF8.self)
        let fields = vdfAppStateFields(text)
        guard let rawAppID = fields["appid"], parseCanonicalAppID(rawAppID) == expectedAppID else {
            return nil
        }
        if let flagsText = fields["stateflags"] {
            guard let flags = Int(flagsText),
                  (flags & 4) != 0,
                  (flags & 1) == 0,
                  (flags & 2048) == 0 else {
                return nil
            }
        }
        let cleanedName = sanitizeGameName(fields["name"] ?? "")
        guard !cleanedName.isEmpty else { return nil }
        let installDir: String?
        if let rawDir = fields["installdir"],
           !rawDir.isEmpty, rawDir != ".", rawDir != "..",
           !rawDir.contains("/"), !rawDir.contains("\\") {
            installDir = rawDir
        } else {
            installDir = nil
        }
        return ParsedManifest(name: cleanedName, installDir: installDir)
    }

    private static func manifestAppID(fromFilename name: String) -> UInt32? {
        guard name.hasPrefix("appmanifest_"), name.hasSuffix(".acf") else { return nil }
        let middle = String(name.dropFirst("appmanifest_".count).dropLast(".acf".count))
        return parseCanonicalAppID(middle)
    }

    private static func parseCanonicalAppID(_ text: String) -> UInt32? {
        guard !text.isEmpty, text.count <= 10,
              text.utf8.allSatisfy({ (48...57).contains($0) }),
              let value = UInt32(text), value > 0, String(value) == text else {
            return nil
        }
        return value
    }

    private static func sanitizeGameName(_ raw: String) -> String {
        let filtered = String(String.UnicodeScalarView(raw.unicodeScalars.filter {
            $0.value >= 0x20 && $0.value != 0x7f
        })).trimmingCharacters(in: .whitespacesAndNewlines)
        return String(filtered.prefix(256))
    }

    // MARK: - Minimal Steam VDF Tokenization

    private enum VDFToken {
        case openBrace
        case closeBrace
        case string(String)
    }

    private static func tokenizeVDF(_ text: String) -> [VDFToken] {
        let scalars = Array(text.unicodeScalars)
        let count = scalars.count
        var tokens: [VDFToken] = []
        var i = 0
        while i < count {
            let s = scalars[i]
            if s == " " || s == "\t" || s == "\r" || s == "\n" {
                i += 1
                continue
            }
            if s == "/", i + 1 < count, scalars[i + 1] == "/" {
                i += 2
                while i < count && scalars[i] != "\n" { i += 1 }
                continue
            }
            if s == "{" {
                tokens.append(.openBrace)
                i += 1
                continue
            }
            if s == "}" {
                tokens.append(.closeBrace)
                i += 1
                continue
            }
            if s == "\"" {
                i += 1
                var value = String.UnicodeScalarView()
                while i < count && scalars[i] != "\"" {
                    if scalars[i] == "\\", i + 1 < count {
                        i += 1
                        switch scalars[i] {
                        case "n": value.append("\n")
                        case "r": value.append("\r")
                        case "t": value.append("\t")
                        case "\\": value.append("\\")
                        case "\"": value.append("\"")
                        default: value.append(scalars[i])
                        }
                    } else {
                        value.append(scalars[i])
                    }
                    i += 1
                }
                if i < count && scalars[i] == "\"" { i += 1 }
                tokens.append(.string(String(value)))
                continue
            }
            let start = i
            while i < count {
                let c = scalars[i]
                if c == " " || c == "\t" || c == "\r" || c == "\n" || c == "{" || c == "}" || c == "\"" {
                    break
                }
                i += 1
            }
            tokens.append(.string(String(String.UnicodeScalarView(scalars[start..<i]))))
        }
        return tokens
    }

    internal static func vdfLibraryPaths(_ text: String) -> [String] {
        let tokens = tokenizeVDF(text)
        var paths: [String] = []
        var stack: [String] = []
        var i = 0
        while i < tokens.count {
            switch tokens[i] {
            case .closeBrace:
                guard !stack.isEmpty else { return [] }
                stack.removeLast()
                i += 1
            case .openBrace:
                return []
            case .string(let rawKey):
                guard i + 1 < tokens.count else { return [] }
                let key = rawKey.lowercased()
                switch tokens[i + 1] {
                case .openBrace:
                    stack.append(key)
                case .closeBrace:
                    return []
                case .string(let value):
                    if stack.count == 2,
                       stack[0] == "libraryfolders",
                       !stack[1].isEmpty,
                       stack[1].utf8.allSatisfy({ (48...57).contains($0) }),
                       key == "path",
                       value.hasPrefix("/") {
                        paths.append(value)
                    }
                }
                i += 2
            }
        }
        return stack.isEmpty ? paths : []
    }

    internal static func vdfAppStateFields(_ text: String) -> [String: String] {
        let tokens = tokenizeVDF(text)
        var fields: [String: String] = [:]
        var stack: [String] = []
        var i = 0
        while i < tokens.count {
            switch tokens[i] {
            case .closeBrace:
                guard !stack.isEmpty else { return [:] }
                stack.removeLast()
                i += 1
            case .openBrace:
                return [:]
            case .string(let rawKey):
                guard i + 1 < tokens.count else { return [:] }
                let key = rawKey.lowercased()
                switch tokens[i + 1] {
                case .openBrace:
                    stack.append(key)
                case .closeBrace:
                    return [:]
                case .string(let value):
                    if stack == ["appstate"], fields[key] == nil {
                        fields[key] = value
                    }
                }
                i += 2
            }
        }
        return stack.isEmpty ? fields : [:]
    }
}

// MARK: - Minimal Read-Only Ext4 Reader

internal final class Ext4Reader {
    struct DirectoryEntry {
        let name: String
        let inode: UInt32
        let fileType: UInt8
    }

    struct Inode {
        let mode: UInt16
        let size: UInt64
        let flags: UInt32
        let blocks512: UInt64
        let fileACLBlock: UInt64
        let blockData: Data

        var fileTypeMask: UInt16 { mode & 0xF000 }
        var isDirectory: Bool { fileTypeMask == 0x4000 }
        var isRegularFile: Bool { fileTypeMask == 0x8000 }
        var isSymlink: Bool { fileTypeMask == 0xA000 }
        var usesExtents: Bool { (flags & 0x80000) != 0 }
    }

    private let fd: Int32
    private let partitionOffset: UInt64
    private let partitionLength: UInt64
    private let blockSize: UInt64
    private let blocksCount: UInt64
    private let inodesCount: UInt32
    private let inodesPerGroup: UInt32
    private let inodeSize: UInt32
    private let groupCount: UInt64
    private let descSize: UInt32
    private let bgdtOffset: UInt64
    let needsRecovery: Bool

    private static let unsupportedIncompatMask: UInt32 = 0x0001 | 0x0010 | 0x8000 | 0x10000
    private static let maximumDirectoryBytes = 4 * 1024 * 1024
    private static let maximumSymlinkDepth = 8
    private static let maximumExtentNodes = 2048

    init(descriptor: Int32, partitionOffset: UInt64, partitionLength: UInt64) throws {
        self.fd = descriptor
        self.partitionOffset = partitionOffset
        self.partitionLength = partitionLength

        guard partitionLength >= 2048 else { throw OfflineSteamGameScannerError.unsupportedFilesystem }
        let sb = try Self.pread(fd: descriptor, offset: partitionOffset + 1024, count: 1024)
        guard sb.leUInt16(at: 0x38) == 0xEF53 else {
            throw OfflineSteamGameScannerError.unsupportedFilesystem
        }
        let logBlockSize = sb.leUInt32(at: 0x18)
        guard logBlockSize <= 6 else { throw OfflineSteamGameScannerError.unsupportedFilesystem }
        let blockSize = UInt64(1024) << logBlockSize

        let incompat = sb.leUInt32(at: 0x60)
        guard (incompat & Self.unsupportedIncompatMask) == 0 else {
            throw OfflineSteamGameScannerError.unsupportedFilesystem
        }
        let is64Bit = (incompat & 0x80) != 0
        var blocksCount = UInt64(sb.leUInt32(at: 0x04))
        if is64Bit {
            blocksCount |= UInt64(sb.leUInt32(at: 0x150)) << 32
        }
        let inodesCount = sb.leUInt32(at: 0x00)
        let firstDataBlock = sb.leUInt32(at: 0x14)
        let blocksPerGroup = sb.leUInt32(at: 0x20)
        let inodesPerGroup = sb.leUInt32(at: 0x28)
        let revLevel = sb.leUInt32(at: 0x4C)
        let inodeSize = revLevel == 0 ? UInt32(128) : UInt32(sb.leUInt16(at: 0x58))
        let rawDescSize = is64Bit ? UInt32(sb.leUInt16(at: 0xFE)) : 32
        let descSize = rawDescSize >= 32 ? rawDescSize : 32

        guard blocksCount > 0,
              inodesCount >= 2,
              blocksPerGroup > 0,
              inodesPerGroup > 0,
              inodeSize >= 128, UInt64(inodeSize) <= blockSize,
              firstDataBlock == (blockSize == 1024 ? 1 : 0),
              blocksCount <= partitionLength / blockSize else {
            throw OfflineSteamGameScannerError.unsupportedFilesystem
        }
        let usableBlocks = blocksCount - UInt64(firstDataBlock)
        let groupCount = (usableBlocks + UInt64(blocksPerGroup) - 1) / UInt64(blocksPerGroup)
        let bgdtRelOffset: UInt64 = blockSize == 1024 ? 2048 : blockSize
        let (bgdtBytes, bgdtOverflow) = groupCount.multipliedReportingOverflow(by: UInt64(descSize))
        guard groupCount > 0, !bgdtOverflow, bgdtRelOffset <= partitionLength, bgdtBytes <= partitionLength - bgdtRelOffset else {
            throw OfflineSteamGameScannerError.unsupportedFilesystem
        }

        self.blockSize = blockSize
        self.blocksCount = blocksCount
        self.inodesCount = inodesCount
        self.inodesPerGroup = inodesPerGroup
        self.inodeSize = inodeSize
        self.groupCount = groupCount
        self.descSize = descSize
        self.bgdtOffset = partitionOffset + bgdtRelOffset
        self.needsRecovery = (incompat & 0x4) != 0
    }

    func fileExists(at path: String) -> Bool {
        guard let ino = lookup(path, followFinalSymlink: true),
              let inode = readInode(ino) else { return false }
        return inode.isRegularFile
    }

    func listDirectory(at path: String) -> [DirectoryEntry]? {
        guard let ino = lookup(path, followFinalSymlink: true),
              let inode = readInode(ino),
              inode.isDirectory else { return nil }
        return readDirectoryEntries(inode)
    }

    func readFile(at path: String, maxBytes: Int) -> Data? {
        guard let ino = lookup(path, followFinalSymlink: true) else { return nil }
        return readRegularFile(inodeNumber: ino, maxBytes: maxBytes)
    }

    func readRegularFile(inodeNumber: UInt32, maxBytes: Int) -> Data? {
        guard let inode = readInode(inodeNumber), inode.isRegularFile else { return nil }
        return readData(inode, maxBytes: maxBytes)
    }

    func readFileTail(at path: String, maxTailBytes: Int) -> Data? {
        guard let ino = lookup(path, followFinalSymlink: true),
              let inode = readInode(ino), inode.isRegularFile else { return nil }
        let size = inode.size
        if size <= UInt64(maxTailBytes) {
            return readData(inode, maxBytes: maxTailBytes)
        }
        let tailOffset = size - UInt64(maxTailBytes)
        guard let raw = readDataRange(inode, startOffset: tailOffset, length: maxTailBytes) else {
            return nil
        }
        // Discard partial first line when reading from the middle of a log file.
        if let newline = raw.firstIndex(of: 0x0A) {
            return Data(raw.suffix(from: raw.index(after: newline)))
        }
        return raw
    }

    func lookup(_ path: String, followFinalSymlink: Bool = true) -> UInt32? {
        let components = path.split(separator: "/").map(String.init)
        return resolve(components: components, startInode: 2, depth: 0, followFinalSymlink: followFinalSymlink)
    }

    private func resolve(
        components: [String],
        startInode: UInt32,
        depth: Int,
        followFinalSymlink: Bool
    ) -> UInt32? {
        guard depth <= Self.maximumSymlinkDepth else { return nil }
        var currentInode = startInode
        for (index, part) in components.enumerated() {
            if part.isEmpty || part == "." { continue }
            guard let dirInode = readInode(currentInode), dirInode.isDirectory,
                  let entries = readDirectoryEntries(dirInode, includeDots: part == ".."),
                  let match = entries.first(where: { $0.name == part }) else {
                return nil
            }
            if part == ".." {
                currentInode = match.inode
                continue
            }
            let isLast = index == components.count - 1
            guard let childInode = readInode(match.inode) else { return nil }
            if childInode.isSymlink && (!isLast || followFinalSymlink) {
                guard let target = readSymlinkTarget(childInode) else { return nil }
                var nextComponents: [String]
                let nextStart: UInt32
                if target.hasPrefix("/") {
                    // Symlinks inside /home/steamos may point at /home/... in the guest root.
                    let adjusted = target.hasPrefix("/home/") ? String(target.dropFirst("/home".count)) : target
                    nextComponents = adjusted.split(separator: "/").map(String.init)
                    nextStart = 2
                } else {
                    nextComponents = target.split(separator: "/").map(String.init)
                    nextStart = currentInode
                }
                if !isLast {
                    nextComponents.append(contentsOf: components[(index + 1)...])
                }
                return resolve(
                    components: nextComponents,
                    startInode: nextStart,
                    depth: depth + 1,
                    followFinalSymlink: followFinalSymlink
                )
            }
            currentInode = match.inode
        }
        return currentInode
    }

    private func readSymlinkTarget(_ inode: Inode) -> String? {
        guard inode.isSymlink, inode.size > 0, inode.size <= 4096 else { return nil }
        let isHugeFile = (inode.flags & 0x40000) != 0
        let eaBlocks: UInt64 = inode.fileACLBlock != 0 ? (isHugeFile ? 1 : blockSize / 512) : 0
        let dataBlocks = inode.blocks512 >= eaBlocks ? inode.blocks512 - eaBlocks : inode.blocks512
        let data: Data?
        if dataBlocks == 0 && !inode.usesExtents && inode.size <= UInt64(inode.blockData.count) {
            data = inode.blockData.prefix(Int(inode.size))
        } else {
            data = readData(inode, maxBytes: 4096)
        }
        guard let data, !data.contains(0) else { return nil }
        return String(data: data, encoding: .utf8)
    }

    private func readInode(_ number: UInt32) -> Inode? {
        guard number >= 1, number <= inodesCount else { return nil }
        let group = UInt64((number - 1) / inodesPerGroup)
        let index = UInt64((number - 1) % inodesPerGroup)
        guard group < groupCount else { return nil }
        let descOffset = bgdtOffset + group * UInt64(descSize)
        guard descOffset <= partitionOffset + partitionLength,
              partitionOffset + partitionLength - descOffset >= UInt64(descSize),
              let desc = try? Self.pread(fd: fd, offset: descOffset, count: Int(descSize)) else { return nil }
        var inodeTable = UInt64(desc.leUInt32(at: 8))
        if descSize >= 64 {
            inodeTable |= UInt64(desc.leUInt32(at: 40)) << 32
        }
        guard inodeTable > 0, inodeTable < blocksCount else { return nil }
        let (tableBytes, o1) = inodeTable.multipliedReportingOverflow(by: blockSize)
        let (entryBytes, o2) = index.multipliedReportingOverflow(by: UInt64(inodeSize))
        let (relOffset, o3) = tableBytes.addingReportingOverflow(entryBytes)
        guard !o1, !o2, !o3, relOffset <= partitionLength, partitionLength - relOffset >= 128,
              let raw = try? Self.pread(fd: fd, offset: partitionOffset + relOffset, count: 128) else { return nil }
        let mode = raw.leUInt16(at: 0x00)
        let sizeLo = UInt64(raw.leUInt32(at: 0x04))
        let sizeHi = (mode & 0xF000) == 0x8000 ? UInt64(raw.leUInt32(at: 0x6C)) : 0
        let flags = raw.leUInt32(at: 0x20)
        let blocksLo = UInt64(raw.leUInt32(at: 0x1C))
        let blocksHi = UInt64(raw.leUInt16(at: 0x74))
        let fileACLLo = UInt64(raw.leUInt32(at: 0x68))
        let fileACLHi = UInt64(raw.leUInt16(at: 0x76))
        let blockData = Data(raw[0x28..<0x64])
        return Inode(
            mode: mode,
            size: sizeLo | (sizeHi << 32),
            flags: flags,
            blocks512: blocksLo | (blocksHi << 32),
            fileACLBlock: fileACLLo | (fileACLHi << 32),
            blockData: blockData
        )
    }

    private func readDirectoryEntries(_ inode: Inode, includeDots: Bool = false) -> [DirectoryEntry]? {
        guard let raw = readData(inode, maxBytes: Self.maximumDirectoryBytes) else { return nil }
        let bsize = Int(blockSize)
        var entries: [DirectoryEntry] = []
        var blockStart = 0
        while blockStart < raw.count {
            let blockEnd = min(blockStart + bsize, raw.count)
            var offset = blockStart
            while offset + 8 <= blockEnd {
                let child = raw.leUInt32(at: offset)
                let recLen = Int(raw.leUInt16(at: offset + 4))
                let nameLen = Int(raw[offset + 6])
                let fileType = raw[offset + 7]
                guard recLen >= 8, recLen % 4 == 0, offset + recLen <= blockEnd else { break }
                if child != 0, nameLen > 0, fileType != 0xDE, 8 + nameLen <= recLen {
                    let nameData = raw[(offset + 8)..<(offset + 8 + nameLen)]
                    let name = String(decoding: nameData, as: UTF8.self)
                    if includeDots || (name != "." && name != "..") {
                        entries.append(DirectoryEntry(name: name, inode: child, fileType: fileType))
                    }
                }
                offset += recLen
            }
            blockStart += bsize
        }
        return entries
    }

    private struct Extent {
        let logicalBlock: UInt64
        let blockCount: UInt64
        let physicalBlock: UInt64 // 0 indicates sparse / unwritten zeros
    }

    private func readData(_ inode: Inode, maxBytes: Int) -> Data? {
        guard inode.size <= UInt64(maxBytes) else { return nil }
        return readDataRange(inode, startOffset: 0, length: Int(inode.size))
    }

    private func readDataRange(_ inode: Inode, startOffset: UInt64, length: Int) -> Data? {
        guard length >= 0, startOffset <= inode.size else { return nil }
        let clampedLength = Int(min(UInt64(length), inode.size - startOffset))
        if clampedLength == 0 { return Data() }
        let endOffset = startOffset + UInt64(clampedLength)
        let firstLogicalBlock = startOffset / blockSize
        let lastLogicalBlock = (endOffset - 1) / blockSize

        guard let extents = collectExtents(inode, minBlock: firstLogicalBlock, maxBlock: lastLogicalBlock) else {
            return nil
        }

        var output = Data(count: clampedLength)
        for extent in extents where extent.physicalBlock != 0 && extent.blockCount > 0 {
            let extStartByte = extent.logicalBlock * blockSize
            let extEndByte = extStartByte + extent.blockCount * blockSize
            let copyStart = max(startOffset, extStartByte)
            let copyEnd = min(endOffset, extEndByte)
            guard copyStart < copyEnd else { continue }
            let fileOffsetWithinExtent = copyStart - extStartByte
            let diskOffset = partitionOffset + extent.physicalBlock * blockSize + fileOffsetWithinExtent
            let byteCount = Int(copyEnd - copyStart)
            guard diskOffset + UInt64(byteCount) <= partitionOffset + partitionLength,
                  let chunk = try? Self.pread(fd: fd, offset: diskOffset, count: byteCount) else {
                return nil
            }
            let outStart = Int(copyStart - startOffset)
            output.replaceSubrange(outStart..<(outStart + byteCount), with: chunk)
        }
        return output
    }

    private func collectExtents(_ inode: Inode, minBlock: UInt64, maxBlock: UInt64) -> [Extent]? {
        if inode.usesExtents {
            var visited = 0
            var extents: [Extent] = []
            guard walkExtentNode(
                inode.blockData,
                expectedMaxDepth: 5,
                minBlock: minBlock,
                maxBlock: maxBlock,
                visited: &visited,
                extents: &extents
            ) else { return nil }
            return extents
        }
        return collectBlockMapExtents(inode, minBlock: minBlock, maxBlock: maxBlock)
    }

    private func walkExtentNode(
        _ node: Data,
        expectedMaxDepth: UInt16,
        minBlock: UInt64,
        maxBlock: UInt64,
        visited: inout Int,
        extents: inout [Extent]
    ) -> Bool {
        visited += 1
        guard visited <= Self.maximumExtentNodes, node.count >= 12 else { return false }
        let magic = node.leUInt16(at: 0)
        let entries = Int(node.leUInt16(at: 2))
        let depth = node.leUInt16(at: 6)
        guard magic == 0xF30A, depth <= expectedMaxDepth, 12 + entries * 12 <= node.count else {
            return false
        }
        if depth == 0 {
            for idx in 0..<entries {
                let base = 12 + idx * 12
                let logical = UInt64(node.leUInt32(at: base))
                let rawLen = UInt64(node.leUInt16(at: base + 4))
                let startHi = UInt64(node.leUInt16(at: base + 6))
                let startLo = UInt64(node.leUInt32(at: base + 8))
                let isUnwritten = rawLen > 32768
                let count = isUnwritten ? rawLen - 32768 : rawLen
                if count == 0 { continue }
                let endLogical = logical + count - 1
                if endLogical < minBlock || logical > maxBlock { continue }
                let physical = isUnwritten ? 0 : ((startHi << 32) | startLo)
                if physical != 0 {
                    guard physical < blocksCount, count <= blocksCount - physical else { return false }
                }
                extents.append(Extent(logicalBlock: logical, blockCount: count, physicalBlock: physical))
            }
            return true
        }
        for idx in 0..<entries {
            let base = 12 + idx * 12
            let indexBlock = UInt64(node.leUInt32(at: base))
            let nextIndexBlock: UInt64? = idx + 1 < entries
                ? UInt64(node.leUInt32(at: 12 + (idx + 1) * 12))
                : nil
            if indexBlock > maxBlock { break }
            if let nextIndexBlock, nextIndexBlock <= minBlock { continue }
            let leafLo = UInt64(node.leUInt32(at: base + 4))
            let leafHi = UInt64(node.leUInt16(at: base + 8))
            let leafBlock = (leafHi << 32) | leafLo
            guard leafBlock > 0, leafBlock < blocksCount,
                  let child = try? readBlock(leafBlock) else { return false }
            guard walkExtentNode(
                child,
                expectedMaxDepth: depth - 1,
                minBlock: minBlock,
                maxBlock: maxBlock,
                visited: &visited,
                extents: &extents
            ) else { return false }
        }
        return true
    }

    private func collectBlockMapExtents(_ inode: Inode, minBlock: UInt64, maxBlock: UInt64) -> [Extent]? {
        var extents: [Extent] = []
        let entriesPerBlock = blockSize / 4

        func appendBlock(_ logical: UInt64, _ physical: UInt64) -> Bool {
            guard logical >= minBlock && logical <= maxBlock else { return true }
            if physical == 0 { return true }
            guard physical < blocksCount else { return false }
            extents.append(Extent(logicalBlock: logical, blockCount: 1, physicalBlock: physical))
            return true
        }

        // Direct blocks 0..<12
        for i in 0..<12 {
            let logical = UInt64(i)
            if logical > maxBlock { return extents }
            let phys = UInt64(inode.blockData.leUInt32(at: i * 4))
            guard appendBlock(logical, phys) else { return nil }
        }
        // Single indirect block 12
        let indirectStart: UInt64 = 12
        let indirectEnd = indirectStart + entriesPerBlock - 1
        if maxBlock >= indirectStart && minBlock <= indirectEnd {
            let indirectBlock = UInt64(inode.blockData.leUInt32(at: 12 * 4))
            if indirectBlock != 0 {
                guard indirectBlock < blocksCount, let data = try? readBlock(indirectBlock) else { return nil }
                for idx in 0..<Int(entriesPerBlock) {
                    let logical = indirectStart + UInt64(idx)
                    if logical > maxBlock { break }
                    let phys = UInt64(data.leUInt32(at: idx * 4))
                    guard appendBlock(logical, phys) else { return nil }
                }
            }
        }
        // Double indirect block 13
        let doubleStart = indirectEnd + 1
        let doubleSpan = entriesPerBlock * entriesPerBlock
        if maxBlock >= doubleStart && minBlock < doubleStart + doubleSpan {
            let doubleBlock = UInt64(inode.blockData.leUInt32(at: 13 * 4))
            if doubleBlock != 0 {
                guard doubleBlock < blocksCount, let l1 = try? readBlock(doubleBlock) else { return nil }
                for i1 in 0..<Int(entriesPerBlock) {
                    let l1Start = doubleStart + UInt64(i1) * entriesPerBlock
                    if l1Start > maxBlock { break }
                    if l1Start + entriesPerBlock <= minBlock { continue }
                    let l2Block = UInt64(l1.leUInt32(at: i1 * 4))
                    if l2Block == 0 { continue }
                    guard l2Block < blocksCount, let l2 = try? readBlock(l2Block) else { return nil }
                    for i2 in 0..<Int(entriesPerBlock) {
                        let logical = l1Start + UInt64(i2)
                        if logical > maxBlock { break }
                        let phys = UInt64(l2.leUInt32(at: i2 * 4))
                        guard appendBlock(logical, phys) else { return nil }
                    }
                }
            }
        }
        return extents
    }

    private func readBlock(_ blockNumber: UInt64) throws -> Data {
        guard blockNumber < blocksCount else { throw OfflineSteamGameScannerError.unsupportedFilesystem }
        return try Self.pread(fd: fd, offset: partitionOffset + blockNumber * blockSize, count: Int(blockSize))
    }

    private static func pread(fd: Int32, offset: UInt64, count: Int) throws -> Data {
        guard count >= 0 else { throw OfflineSteamGameScannerError.unreadableDisk }
        var data = Data(count: count)
        var done = 0
        try data.withUnsafeMutableBytes { buffer in
            guard let base = buffer.baseAddress else { return }
            while done < count {
                let n = Darwin.pread(fd, base.advanced(by: done), count - done, off_t(offset) + off_t(done))
                if n < 0 && errno == EINTR { continue }
                guard n > 0 else { throw OfflineSteamGameScannerError.unreadableDisk }
                done += n
            }
        }
        return data
    }
}

private extension Data {
    func leUInt16(at offset: Int) -> UInt16 {
        UInt16(self[offset]) | (UInt16(self[offset + 1]) << 8)
    }

    func leUInt32(at offset: Int) -> UInt32 {
        UInt32(self[offset])
            | (UInt32(self[offset + 1]) << 8)
            | (UInt32(self[offset + 2]) << 16)
            | (UInt32(self[offset + 3]) << 24)
    }
}
