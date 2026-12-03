import Darwin
import Foundation
import XCTest
@testable import BrinewellCore

final class OfflineSteamGameScannerTests: XCTestCase {
    private func withDirectory(_ body: (URL) throws -> Void) throws {
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        try body(directory)
    }

    func testVDFLibraryPathsAndManifestParsing() {
        let libraryVDF = """
        // Steam library folders
        "libraryfolders"
        {
            "0"
            {
                "path"      "/home/steamos/.local/share/Steam"
                "apps"
                {
                    "782330" "12345"
                }
            }
            "1"
            {
                "path"      "/run/media/bw-deadbeef"
            }
            "notnumeric"
            {
                "path"      "/home/steamos/ignored"
            }
            "2"
            {
                "path"      "relative/ignored"
            }
        }
        """
        XCTAssertEqual(
            OfflineSteamGameScanner.vdfLibraryPaths(libraryVDF),
            ["/home/steamos/.local/share/Steam", "/run/media/bw-deadbeef"]
        )
        XCTAssertEqual(OfflineSteamGameScanner.vdfLibraryPaths("\"libraryfolders\" { \"0\" { "), [])

        let manifest = """
        "AppState"
        {
            "appid"         "1245620"
            "name"          "ELDEN \\"RING\\""
            "StateFlags"    "4"
            "installdir"    "ELDEN RING"
            "InstalledDepots"
            {
                "1245621"
                {
                    "name"  "ignored nested name"
                }
            }
        }
        """
        let fields = OfflineSteamGameScanner.vdfAppStateFields(manifest)
        XCTAssertEqual(fields["appid"], "1245620")
        XCTAssertEqual(fields["name"], "ELDEN \"RING\"")
        XCTAssertEqual(fields["stateflags"], "4")
        XCTAssertEqual(fields["installdir"], "ELDEN RING")
        XCTAssertEqual(OfflineSteamGameScanner.vdfAppStateFields("\"AppState\" { \"appid\" \"1\""), [:])
    }

    func testScansRealExt4HomePartitionAndSharedFolder() throws {
        try requireMke2fs()
        try withDirectory { directory in
            let shareDir = directory.appendingPathComponent("SharedSteamLib", isDirectory: true)
            let shareSteamApps = shareDir.appendingPathComponent("steamapps", isDirectory: true)
            try FileManager.default.createDirectory(at: shareSteamApps, withIntermediateDirectories: true)
            try "\"libraryfolder\" {}\n".write(
                to: shareDir.appendingPathComponent("libraryfolder.vdf"),
                atomically: true,
                encoding: .utf8
            )
            try writeManifest(appID: 1_245_620, name: "ELDEN RING", stateFlags: 4, installDir: "ELDEN RING", in: shareSteamApps)
            try writeManifest(appID: 999_003, name: "Shared Compat Tool", stateFlags: 4, installDir: "SharedTool", in: shareSteamApps)
            let sharedToolDir = shareSteamApps.appendingPathComponent("common/SharedTool", isDirectory: true)
            try FileManager.default.createDirectory(at: sharedToolDir, withIntermediateDirectories: true)
            try "tool\n".write(to: sharedToolDir.appendingPathComponent("compatibilitytool.vdf"), atomically: true, encoding: .utf8)
            try FileManager.default.createSymbolicLink(
                at: shareSteamApps.appendingPathComponent("appmanifest_999004.acf"),
                withDestinationURL: shareSteamApps.appendingPathComponent("appmanifest_1245620.acf")
            )

            let sharedFolder = VMSharedFolder(path: shareDir.path, readOnly: false)
            let resolvedShare = try sharedFolder.resolvedPath()
            let shareID = VMSharedFolder.shareIdentifier(forResolvedPath: resolvedShare)

            let staging = directory.appendingPathComponent("home-root", isDirectory: true)
            let steamRoot = staging.appendingPathComponent("steamos/.local/share/Steam", isDirectory: true)
            let configDir = steamRoot.appendingPathComponent("config", isDirectory: true)
            let logsDir = steamRoot.appendingPathComponent("logs", isDirectory: true)
            let steamApps = steamRoot.appendingPathComponent("steamapps", isDirectory: true)
            let extraSteamApps = staging.appendingPathComponent("steamos/ExtraSteamLib/steamapps", isDirectory: true)
            for dir in [configDir, logsDir, steamApps, extraSteamApps] {
                try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            }

            let libraryFolders = """
            "libraryfolders"
            {
                "0"
                {
                    "path" "/home/steamos/.local/share/Steam"
                }
                "1"
                {
                    "path" "/home/steamos/ExtraSteamLib"
                }
                "2"
                {
                    "path" "/run/media/bw-\(shareID.prefix(8))"
                }
            }
            """
            try libraryFolders.write(to: configDir.appendingPathComponent("libraryfolders.vdf"), atomically: true, encoding: .utf8)

            let compatLog = """
            [2026-12-01 00:00:00] Client version: 100
            [2026-12-01 00:00:01] Registering tool old_tool, AppID 782330
            [2026-12-02 00:00:00] Client version: 101
            [2026-12-02 00:00:01] Registering tool proton_experimental, AppID 1493710
            """
            try compatLog.write(to: logsDir.appendingPathComponent("compat_log.txt"), atomically: true, encoding: .utf8)

            try writeManifest(appID: 782_330, name: "DOOM Eternal", stateFlags: 4, installDir: "DOOMEternal", in: steamApps)
            try writeManifest(appID: 1_091_500, name: "Cyberpunk 2077", stateFlags: 1026, installDir: "Cyberpunk 2077", in: steamApps)
            try writeManifest(appID: 228_980, name: "Steamworks Common Redistributables", stateFlags: 4, installDir: "Steamworks Shared", in: steamApps)
            try writeManifest(appID: 1_493_710, name: "Proton Experimental", stateFlags: 4, installDir: "Proton - Experimental", in: steamApps)
            try writeManifest(appID: 999_001, name: "Custom Tool", stateFlags: 4, installDir: "CustomTool", in: steamApps)
            let customToolDir = steamApps.appendingPathComponent("common/CustomTool", isDirectory: true)
            try FileManager.default.createDirectory(at: customToolDir, withIntermediateDirectories: true)
            try "tool\n".write(to: customToolDir.appendingPathComponent("toolmanifest.vdf"), atomically: true, encoding: .utf8)
            try FileManager.default.createSymbolicLink(
                at: steamApps.appendingPathComponent("appmanifest_999002.acf"),
                withDestinationURL: URL(fileURLWithPath: "appmanifest_782330.acf")
            )
            try writeManifest(appID: 814_380, name: "Sekiro", stateFlags: 4, installDir: "Sekiro", in: extraSteamApps)

            let disk = try makeSteamOSDisk(in: directory, stagingDir: staging, blockSize: 4096, extraArgs: [])
            let result = try OfflineSteamGameScanner.scan(diskImagePath: disk.path, sharedFolder: sharedFolder)
            XCTAssertFalse(result.diskNeedsRecovery)
            XCTAssertEqual(result.inaccessibleLibraries, [])
            XCTAssertEqual(
                result.games,
                [
                    InstalledSteamGame(appID: 782_330, name: "DOOM Eternal"),
                    InstalledSteamGame(appID: 1_245_620, name: "ELDEN RING"),
                    InstalledSteamGame(appID: 814_380, name: "Sekiro"),
                ]
            )
        }
    }

    func testReportsInaccessibleLibrariesAndDirtyRecoveryFlag() throws {
        try requireMke2fs()
        try withDirectory { directory in
            let staging = directory.appendingPathComponent("home-root", isDirectory: true)
            let steamRoot = staging.appendingPathComponent("steamos/.local/share/Steam", isDirectory: true)
            let configDir = steamRoot.appendingPathComponent("config", isDirectory: true)
            let steamApps = steamRoot.appendingPathComponent("steamapps", isDirectory: true)
            try FileManager.default.createDirectory(at: configDir, withIntermediateDirectories: true)
            try FileManager.default.createDirectory(at: steamApps, withIntermediateDirectories: true)
            let libraryFolders = """
            "libraryfolders"
            {
                "0" { "path" "/home/steamos/.local/share/Steam" }
                "1" { "path" "/run/media/bw-deadbeef" }
            }
            """
            try libraryFolders.write(to: configDir.appendingPathComponent("libraryfolders.vdf"), atomically: true, encoding: .utf8)
            try writeManifest(appID: 782_330, name: "DOOM Eternal", stateFlags: 4, installDir: "DOOMEternal", in: steamApps)

            let disk = try makeSteamOSDisk(in: directory, stagingDir: staging, blockSize: 4096, extraArgs: [])
            // Set EXT4_FEATURE_INCOMPAT_RECOVER (0x4) in the home superblock.
            let handle = try FileHandle(forUpdating: disk)
            defer { try? handle.close() }
            let incompatOffset = UInt64(46_925_824) * 512 + 1024 + 0x60
            try handle.seek(toOffset: incompatOffset)
            let raw = try XCTUnwrap(handle.read(upToCount: 4))
            var incompat = UInt32(raw[0]) | (UInt32(raw[1]) << 8) | (UInt32(raw[2]) << 16) | (UInt32(raw[3]) << 24)
            incompat |= 0x4
            var patched = Data(count: 4)
            for idx in 0..<4 { patched[idx] = UInt8(truncatingIfNeeded: incompat >> (idx * 8)) }
            try handle.seek(toOffset: incompatOffset)
            try handle.write(contentsOf: patched)
            try handle.close()

            let missingShare = VMSharedFolder(
                path: directory.appendingPathComponent("DisconnectedDrive").path,
                readOnly: false
            )
            let result = try OfflineSteamGameScanner.scan(diskImagePath: disk.path, sharedFolder: missingShare)
            XCTAssertTrue(result.diskNeedsRecovery)
            XCTAssertFalse(result.inaccessibleLibraries.isEmpty)
            XCTAssertEqual(result.games, [InstalledSteamGame(appID: 782_330, name: "DOOM Eternal")])
        }
    }

    func testRejectsExclusivelyLockedDiskImage() throws {
        try requireMke2fs()
        try withDirectory { directory in
            let staging = directory.appendingPathComponent("home-root", isDirectory: true)
            try FileManager.default.createDirectory(at: staging, withIntermediateDirectories: true)
            let disk = try makeSteamOSDisk(in: directory, stagingDir: staging, blockSize: 4096, extraArgs: [])

            let fd = open(disk.path, O_RDWR)
            XCTAssertGreaterThanOrEqual(fd, 0)
            defer { close(fd) }
            XCTAssertEqual(flock(fd, LOCK_EX | LOCK_NB), 0)
            defer { flock(fd, LOCK_UN) }

            XCTAssertThrowsError(try OfflineSteamGameScanner.scan(diskImagePath: disk.path)) { error in
                guard case OfflineSteamGameScannerError.diskInUse = error else {
                    XCTFail("Expected diskInUse error, got \(error)")
                    return
                }
            }
        }
    }

    func testScansLegacyBlockMapAndRelativeParentSymlink() throws {
        try requireMke2fs()
        try withDirectory { directory in
            let staging = directory.appendingPathComponent("home-root", isDirectory: true)
            let steamRoot = staging.appendingPathComponent("steamos/.local/share/Steam", isDirectory: true)
            let externalConfig = staging.appendingPathComponent("steamos/.local/share/steam-config", isDirectory: true)
            let steamApps = steamRoot.appendingPathComponent("steamapps", isDirectory: true)
            try FileManager.default.createDirectory(at: externalConfig, withIntermediateDirectories: true)
            try FileManager.default.createDirectory(at: steamApps, withIntermediateDirectories: true)
            try "\"libraryfolders\" { \"0\" { \"path\" \"/home/steamos/.local/share/Steam\" } }\n"
                .write(to: externalConfig.appendingPathComponent("libraryfolders.vdf"), atomically: true, encoding: .utf8)
            // Relative symlink traversing ".." out of Steam into ../steam-config
            try FileManager.default.createSymbolicLink(
                atPath: steamRoot.appendingPathComponent("config").path,
                withDestinationPath: "../steam-config"
            )
            // Manifest > 16 KiB with 1024-byte blocks crosses past the 12 direct blocks into single-indirect blocks.
            let padding = String(repeating: "// pad line for single indirect block coverage\n", count: 400)
            let largeManifest = """
            \(padding)
            "AppState"
            {
                "appid"         "570"
                "name"          "Dota 2"
                "StateFlags"    "4"
                "installdir"    "dota 2 beta"
            }
            """
            try largeManifest.write(
                to: steamApps.appendingPathComponent("appmanifest_570.acf"),
                atomically: true,
                encoding: .utf8
            )

            let disk = try makeSteamOSDisk(
                in: directory,
                stagingDir: staging,
                blockSize: 1024,
                extraArgs: ["-O", "^extent,^64bit"]
            )
            let result = try OfflineSteamGameScanner.scan(diskImagePath: disk.path)
            XCTAssertEqual(result.games, [InstalledSteamGame(appID: 570, name: "Dota 2")])
        }
    }

    func testFindsInitializedSharedFolderLibraryWithoutLibraryFoldersVDF() throws {
        try requireMke2fs()
        try withDirectory { directory in
            let shareDir = directory.appendingPathComponent("ExternalShare", isDirectory: true)
            let libraryDir = shareDir.appendingPathComponent("SteamLibrary", isDirectory: true)
            let steamApps = libraryDir.appendingPathComponent("steamapps", isDirectory: true)
            try FileManager.default.createDirectory(at: steamApps, withIntermediateDirectories: true)
            try "\"libraryfolder\" {}\n".write(
                to: libraryDir.appendingPathComponent("libraryfolder.vdf"),
                atomically: true,
                encoding: .utf8
            )
            try writeManifest(appID: 1_174_180, name: "Red Dead Redemption 2", stateFlags: 4, installDir: "Red Dead Redemption 2", in: steamApps)

            let staging = directory.appendingPathComponent("home-root", isDirectory: true)
            try FileManager.default.createDirectory(at: staging, withIntermediateDirectories: true)
            let disk = try makeSteamOSDisk(in: directory, stagingDir: staging, blockSize: 4096, extraArgs: [])

            let result = try OfflineSteamGameScanner.scan(
                diskImagePath: disk.path,
                sharedFolder: VMSharedFolder(path: shareDir.path, readOnly: false)
            )
            XCTAssertEqual(result.games, [InstalledSteamGame(appID: 1_174_180, name: "Red Dead Redemption 2")])
            XCTAssertEqual(result.inaccessibleLibraries, [])
        }
    }

    private func requireMke2fs() throws {
        guard FileManager.default.isExecutableFile(atPath: "/opt/homebrew/bin/mke2fs") else {
            throw XCTSkip("mke2fs is not installed")
        }
    }

    private func writeManifest(
        appID: UInt32,
        name: String,
        stateFlags: Int,
        installDir: String,
        in steamApps: URL
    ) throws {
        let content = """
        "AppState"
        {
            "appid"         "\(appID)"
            "name"          "\(name)"
            "StateFlags"    "\(stateFlags)"
            "installdir"    "\(installDir)"
        }
        """
        try content.write(
            to: steamApps.appendingPathComponent("appmanifest_\(appID).acf"),
            atomically: true,
            encoding: .utf8
        )
    }

    private func makeSteamOSDisk(
        in directory: URL,
        stagingDir: URL,
        blockSize: Int,
        extraArgs: [String]
    ) throws -> URL {
        let ext4Image = directory.appendingPathComponent("home-\(UUID().uuidString).ext4")
        let make = Process()
        make.executableURL = URL(fileURLWithPath: "/opt/homebrew/bin/mke2fs")
        make.arguments = ["-t", "ext4", "-b", String(blockSize), "-d", stagingDir.path]
            + extraArgs + [ext4Image.path, "16M"]
        make.standardOutput = FileHandle.nullDevice
        make.standardError = FileHandle.nullDevice
        try make.run()
        make.waitUntilExit()
        guard make.terminationStatus == 0 else {
            throw XCTSkip("mke2fs failed with status \(make.terminationStatus)")
        }

        let disk = directory.appendingPathComponent("SteamOS-\(UUID().uuidString).img")
        try SteamOSDisk.createBlank(at: disk, capacityGiB: 64)
        let ext4Data = try Data(contentsOf: ext4Image)
        let handle = try FileHandle(forUpdating: disk)
        defer { try? handle.close() }
        try handle.seek(toOffset: UInt64(46_925_824) * 512)
        try handle.write(contentsOf: ext4Data)
        return disk
    }
}
