import Darwin
import Foundation
import XCTest
@testable import BrinewellCore

final class ShaderCacheManagerTests: XCTestCase {
    private func makeTempDir() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("brinewell-shader-cache-test-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        addTeardownBlock { try? FileManager.default.removeItem(at: dir) }
        return dir
    }

    private func writeFile(_ url: URL, bytes: Int) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data(repeating: 0x41, count: bytes).write(to: url)
    }

    func testScanAndClearPerGameAndBackend() throws {
        let root = try makeTempDir()
        let manager = ShaderCacheManager(userCacheURL: root)

        // D3DMetal game + paired d3dm/bw-<key>
        let d3dmKey = "steam-2358720-abcdef0123456789"
        let d3dmDir = manager.unifiedRootURL.appendingPathComponent("d3dmetal/\(d3dmKey)", isDirectory: true)
        try writeFile(d3dmDir.appendingPathComponent("metal/functions.data"), bytes: 4096)
        try """
        {"schemaVersion":1,"backend":"d3dmetal","gameKey":"\(d3dmKey)","displayName":"b1-Win64-Shipping.exe","steamAppId":"2358720","d3dmProgName":"bw-\(d3dmKey)","updatedAt":1700000000}
        """.data(using: .utf8)!.write(to: d3dmDir.appendingPathComponent("meta.json"))
        let pairedD3DM = root.appendingPathComponent("d3dm/bw-\(d3dmKey)/shaders.cache/blob", isDirectory: false)
        try writeFile(pairedD3DM, bytes: 8192)
        // Unrelated d3dm entry must never be deleted
        let unrelatedD3DM = root.appendingPathComponent("d3dm/other_app/shaders.cache/blob", isDirectory: false)
        try writeFile(unrelatedD3DM, bytes: 1024)

        // Mullion game
        let mulKey = "exe-1111222233334444"
        let mulDir = manager.unifiedRootURL.appendingPathComponent("mullion/\(mulKey)", isDirectory: true)
        try writeFile(mulDir.appendingPathComponent("pipelines_d3d11_400_v122_0.metallib"), bytes: 2048)

        // KosmicKrisp game
        let kkKey = "system"
        let kkDir = manager.unifiedRootURL.appendingPathComponent("kosmickrisp/\(kkKey)", isDirectory: true)
        try writeFile(kkDir.appendingPathComponent("pipelines_v1_0.metallib"), bytes: 1024)
        try """
        {"schemaVersion":1,"backend":"kosmickrisp","gameKey":"system","displayName":"SteamOS System","updatedAt":1700000100}
        """.data(using: .utf8)!.write(to: kkDir.appendingPathComponent("meta.json"))

        let summary = manager.scan()
        XCTAssertEqual(summary.entries.count, 3)
        let d3dEntry = try XCTUnwrap(summary.entries.first { $0.backend == .d3dmetal })
        XCTAssertEqual(d3dEntry.displayName, "b1-Win64-Shipping.exe")
        XCTAssertEqual(d3dEntry.steamAppId, "2358720")
        XCTAssertEqual(d3dEntry.paths.count, 2)
        XCTAssertGreaterThan(d3dEntry.sizeBytes, 8192)

        // Clear single D3DMetal entry removes both unified dir and paired d3dm dir
        try manager.clearEntry(d3dEntry)
        XCTAssertFalse(FileManager.default.fileExists(atPath: d3dmDir.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: root.appendingPathComponent("d3dm/bw-\(d3dmKey)").path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: unrelatedD3DM.path))

        // Clear Mullion backend leaves KosmicKrisp intact
        try manager.clearBackend(.mullion)
        let afterMullion = manager.scan()
        XCTAssertEqual(afterMullion.entries.map(\.backend), [.kosmickrisp])
        XCTAssertEqual(afterMullion.entries.first?.displayName, "SteamOS System")

        // Clear all
        try manager.clearAll()
        XCTAssertTrue(manager.scan().entries.isEmpty)
    }

    func testLegacyCleanupAndStaleGPUArchiverPruning() throws {
        let root = try makeTempDir()
        let manager = ShaderCacheManager(userCacheURL: root)

        try writeFile(root.appendingPathComponent("brinewell-metal/old/functions.data"), bytes: 4096)
        try writeFile(root.appendingPathComponent("mullion/Game.exe/shaders.db"), bytes: 4096)
        try writeFile(root.appendingPathComponent("d3dm/virgl_render_server/shaders.cache/a"), bytes: 4096)
        let oldGA = root.appendingPathComponent("com.apple.gpuarchiver/gpuarchiver-111111")
        let freshGA = root.appendingPathComponent("com.apple.gpuarchiver/gpuarchiver-222222")
        try writeFile(oldGA.appendingPathComponent("blob"), bytes: 4096)
        try writeFile(freshGA.appendingPathComponent("blob"), bytes: 4096)

        // Backdate oldGA by 10 minutes
        let oldTime = Date().addingTimeInterval(-600)
        try FileManager.default.setAttributes([.modificationDate: oldTime], ofItemAtPath: oldGA.path)

        let pruned = manager.pruneStaleGPUArchiverFolders(minimumAge: 300)
        XCTAssertEqual(pruned, 1)
        XCTAssertFalse(FileManager.default.fileExists(atPath: oldGA.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: freshGA.path))

        let summary = manager.scan()
        XCTAssertGreaterThan(summary.legacyBytes, 0)
        let reclaimed = try manager.cleanLegacyAndStaleCaches()
        XCTAssertGreaterThan(reclaimed, 0)
        XCTAssertEqual(manager.scan().legacyBytes, 0)
    }

    func testRejectsPathTraversalInD3DMMeta() throws {
        let root = try makeTempDir()
        let manager = ShaderCacheManager(userCacheURL: root)

        let victim = root.appendingPathComponent("d3dm/keep-me", isDirectory: true)
        try writeFile(victim.appendingPathComponent("file"), bytes: 128)

        let key = "exe-deadbeef12345678"
        let dir = manager.unifiedRootURL.appendingPathComponent("d3dmetal/\(key)", isDirectory: true)
        try writeFile(dir.appendingPathComponent("metal/a"), bytes: 128)
        try """
        {"schemaVersion":1,"backend":"d3dmetal","gameKey":"\(key)","displayName":"Evil.exe","d3dmProgName":"../keep-me"}
        """.data(using: .utf8)!.write(to: dir.appendingPathComponent("meta.json"))

        let entry = try XCTUnwrap(manager.scan().entries.first)
        XCTAssertNil(entry.d3dmProgName)
        try manager.clearEntry(entry)
        XCTAssertTrue(FileManager.default.fileExists(atPath: victim.path))
    }
}
