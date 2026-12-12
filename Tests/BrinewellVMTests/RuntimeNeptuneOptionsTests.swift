import BrinewellCore
import Darwin
import Foundation
import XCTest
@testable import BrinewellVMRuntime

final class RuntimeNeptuneOptionsTests: XCTestCase {
    private var packageRoot: URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
    }

    private func machoData(_ cpuTypes: [UInt32]) -> Data {
        guard let first = cpuTypes.first else { return Data() }
        if cpuTypes.count == 1 {
            var data = Data([0xCF, 0xFA, 0xED, 0xFE])
            withUnsafeBytes(of: first.littleEndian) { data.append(contentsOf: $0) }
            return data
        }
        var data = Data([0xCA, 0xFE, 0xBA, 0xBE])
        withUnsafeBytes(of: UInt32(cpuTypes.count).bigEndian) { data.append(contentsOf: $0) }
        for cpuType in cpuTypes {
            withUnsafeBytes(of: cpuType.bigEndian) { data.append(contentsOf: $0) }
            data.append(Data(count: 16))
        }
        return data
    }

    private func withNativeRuntime(
        frameworkCPU: [UInt32] = [0x0100_000C],
        adapterCPU: [UInt32] = [0x0100_000C],
        workerCPU: [UInt32] = [0x0100_000C],
        arguments: [String] = [],
        check: (RuntimeOptions) throws -> Void
    ) throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }
        let contents = root.appendingPathComponent("Contents", isDirectory: true)
        let resources = contents.appendingPathComponent("Resources/Runtime", isDirectory: true)
        let helpers = contents.appendingPathComponent("Helpers", isDirectory: true)
        let frameworks = contents.appendingPathComponent("Frameworks", isDirectory: true)
        let run = root.appendingPathComponent("run", isDirectory: true)
        for directory in [resources, helpers, frameworks] {
            try fm.createDirectory(at: directory, withIntermediateDirectories: true)
        }
        try fm.createDirectory(at: run, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        for name in ["Image", "initramfs.cpio.gz", "brinewell-layer.img", "gvproxy"] {
            let url = resources.appendingPathComponent(name)
            try Data().write(to: url)
            try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: url.path)
        }
        let renderer = helpers.appendingPathComponent("virgl_render_server")
        try machoData(workerCPU).write(to: renderer)
        try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: renderer.path)
        try machoData(adapterCPU).write(to: frameworks.appendingPathComponent("libd3dmetal-native.dylib"))
        try Data().write(to: frameworks.appendingPathComponent("libvulkan_kosmickrisp.dylib"))

        let frameworkRoot = root.appendingPathComponent("external", isDirectory: true)
        let bundle = frameworkRoot.appendingPathComponent("D3DMetal.framework", isDirectory: true)
        let versionDirectory = bundle.appendingPathComponent("Versions/A", isDirectory: true)
        try fm.createDirectory(at: versionDirectory, withIntermediateDirectories: true)
        try machoData(frameworkCPU).write(to: versionDirectory.appendingPathComponent("D3DMetal"))

        let disk = root.appendingPathComponent("disk.img")
        try Data(count: 1 << 20).write(to: disk)
        let options = try RuntimeOptions(arguments: [
            "--resources", resources.path,
            "--disk", disk.path,
            "--cpus", "1",
            "--memory-gib", "1",
            "--run-directory", run.path,
            "--graphics-backend", "neptune",
            "--d3dmetal-framework", bundle.path,
        ] + arguments)
        defer { close(options.diskFD) }
        try check(options)
    }

    private func withPackagedRuntime(_ arguments: [String], check: (RuntimeOptions) throws -> Void) throws {
        let contents = packageRoot.appendingPathComponent("build/Brinewell.app/Contents", isDirectory: true)
        let resources = contents.appendingPathComponent("Resources/Runtime", isDirectory: true)
        guard FileManager.default.fileExists(atPath: resources.path) else {
            throw XCTSkip("built app bundle is unavailable")
        }

        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let disk = root.appendingPathComponent("disk.img")
        try Data(count: 1 << 20).write(to: disk)
        let run = root.appendingPathComponent("run", isDirectory: true)
        try FileManager.default.createDirectory(at: run, withIntermediateDirectories: false,
                                                attributes: [.posixPermissions: 0o700])

        let options = try RuntimeOptions(arguments: [
            "--resources", resources.path,
            "--disk", disk.path,
            "--cpus", "1",
            "--memory-gib", "1",
            "--run-directory", run.path,
        ] + arguments)
        defer { close(options.diskFD) }
        try check(options)
    }

    private func externalFramework() throws -> URL {
        if let path = ProcessInfo.processInfo.environment["D3DMETAL_FRAMEWORK_PATH"], !path.isEmpty {
            return URL(fileURLWithPath: path)
        }
        let framework = packageRoot.deletingLastPathComponent()
            .appendingPathComponent("Frameworks/D3DMetal.framework", isDirectory: true)
        guard (try? D3DMetalFramework.inspect(at: framework)) != nil else {
            throw XCTSkip("Set D3DMETAL_FRAMEWORK_PATH to an arm64 D3DMetal framework")
        }
        return framework
    }

    func testNeptunePreflightAcceptsPackagedNativeWorkerAndExternalFramework() throws {
        let framework = try externalFramework()
        try withPackagedRuntime([
            "--graphics-backend", "neptune",
            "--d3dmetal-framework", framework.path,
            "--neptune-aperture-mib", "32768",
        ]) { options in
            let support = try XCTUnwrap(options.neptune)
            XCTAssertEqual(options.graphicsBackend, .neptune)
            XCTAssertEqual(support.apertureMiB, 32768)
            XCTAssertFalse(support.multiRing)
            guard case .d3dmetal(_, let version) = support.backend else {
                return XCTFail("expected the D3DMetal backend")
            }
            XCTAssertEqual(version, try D3DMetalFramework.inspect(at: framework).version?.displayVersion)
            XCTAssertEqual(try MachOArchitecture.architectures(at: support.adapter), ["arm64"])
            XCTAssertEqual(try MachOArchitecture.architectures(at: support.server), ["arm64"])
        }
    }

    func testNeptuneAcceptsThinArmAndUniversalWorker() throws {
        try withNativeRuntime(workerCPU: [0x0100_000C]) { options in
            let support = try XCTUnwrap(options.neptune)
            XCTAssertEqual(try MachOArchitecture.architectures(at: support.server), ["arm64"])
        }
        try withNativeRuntime(workerCPU: [0x0100_0007, 0x0100_000C]) { options in
            let support = try XCTUnwrap(options.neptune)
            XCTAssertEqual(try MachOArchitecture.architectures(at: support.server), ["arm64", "x86_64"])
        }
    }

    func testNeptuneRejectsIntelOnlyFrameworkAdapterAndWorker() throws {
        do {
            try withNativeRuntime(frameworkCPU: [0x0100_0007]) { _ in XCTFail("Intel-only framework accepted") }
            XCTFail("Intel-only framework accepted")
        } catch let error as RuntimeError {
            XCTAssertTrue(error.description.contains("x86_64-only"))
            XCTAssertTrue(error.description.contains("Game Porting Toolkit 4 beta 4 or later"))
        }
        do {
            try withNativeRuntime(adapterCPU: [0x0100_0007]) { _ in XCTFail("Intel-only adapter accepted") }
            XCTFail("Intel-only adapter accepted")
        } catch let error as RuntimeError {
            XCTAssertEqual(error.description, "Neptune is not available: libd3dmetal-native.dylib is not arm64")
        }
        do {
            try withNativeRuntime(workerCPU: [0x0100_0007]) { _ in XCTFail("Intel-only worker accepted") }
            XCTFail("Intel-only worker accepted")
        } catch let error as RuntimeError {
            XCTAssertEqual(error.description, "Neptune is not available: virgl_render_server has no arm64 slice")
        }
    }

    func testNativePreflightPreservesPerGameSettings() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: root) }
        let overrides = root.appendingPathComponent("overrides.json")
        try GameGraphicsBackendCodec.write([814380: .neptune, 782330: .venus], to: overrides)
        try withNativeRuntime(arguments: ["--game-graphics-backends", overrides.path]) { options in
            XCTAssertEqual(options.gameGraphicsBackends, [814380: .neptune, 782330: .venus])
            XCTAssertEqual(options.graphicsBackend, .neptune)
            XCTAssertTrue(options.availableBackends.contains(.neptune))
        }
    }

    func testMullionPreflightUsesPackagedArm64Backend() throws {
        let adapter = packageRoot.appendingPathComponent("build/Brinewell.app/Contents/Frameworks/libmullion-native.dylib")
        guard FileManager.default.isReadableFile(atPath: adapter.path) else {
            throw XCTSkip("packaged Mullion backend is unavailable")
        }
        try withPackagedRuntime(["--graphics-backend", "mullion", "--neptune-multi-ring", "1"]) { options in
            let support = try XCTUnwrap(options.neptune)
            XCTAssertEqual(options.graphicsBackend, .mullion)
            guard case .mullion = support.backend else {
                return XCTFail("expected the Mullion backend")
            }
            XCTAssertEqual(support.adapter.path, adapter.path)
            XCTAssertTrue(try MachOArchitecture.architectures(at: support.adapter).contains("arm64"))
            XCTAssertTrue(support.multiRing)
        }
    }

    func testUnspecifiedBackendDefaultsToAutomatic() throws {
        let framework = try externalFramework()
        try withPackagedRuntime(["--d3dmetal-framework", framework.path]) { options in
            XCTAssertEqual(options.graphicsBackend, .automatic)
            XCTAssertTrue(options.availableBackends.contains(.automatic))
            XCTAssertTrue(options.availableBackends.contains(.neptune))
            XCTAssertEqual(options.availableBackends.contains(.mullion), options.neptuneMullion != nil)
            let support = try XCTUnwrap(options.neptune)
            guard case .d3dmetal = support.backend else {
                return XCTFail("expected the D3DMetal backend")
            }
        }
    }

    func testMissingDefaultFrameworkDoesNotFallBackToVenus() throws {
        do {
            try withPackagedRuntime([]) { _ in XCTFail("D3DMetal requires a framework") }
            XCTFail("missing framework was accepted")
        } catch let error as RuntimeError {
            XCTAssertEqual(error.description, "Neptune is not available: D3DMetal framework path is not configured")
        }
    }

    func testVenusCanStillBeSelectedWithoutD3DMetal() throws {
        try withPackagedRuntime(["--graphics-backend", "venus"]) { options in
            XCTAssertEqual(options.graphicsBackend, .venus)
            // Venus itself never depends on the D3DMetal framework; the
            // initial support is simply any validated Neptune fallback.
            XCTAssertEqual(options.neptune != nil,
                           options.neptuneD3DMetal != nil || options.neptuneMullion != nil)
            XCTAssertTrue(options.availableBackends.contains(.venus))
            XCTAssertEqual(options.availableBackends.contains(.automatic), options.availableBackends.contains(.neptune))
            XCTAssertEqual(options.neptuneReasons[.automatic], options.neptuneReasons[.neptune])
        }
    }

    func testInvalidBackendIsRejectedStrictly() throws {
        for value in ["Automatic", "auto", "neptune "] {
            do {
                try withPackagedRuntime(["--graphics-backend", value]) { _ in XCTFail("invalid backend accepted") }
                XCTFail("invalid backend accepted")
            } catch let error as RuntimeError {
                XCTAssertEqual(error.description, "invalid graphics backend: \(value)")
            }
        }
    }

    func testAutomaticRequiresD3DMetal() throws {
        do {
            try withPackagedRuntime(["--graphics-backend", "automatic"]) { _ in XCTFail("missing framework accepted") }
            XCTFail("missing framework accepted")
        } catch let error as RuntimeError {
            XCTAssertEqual(error.description, "Neptune is not available: D3DMetal framework path is not configured")
        }
    }

    func testGameGraphicsBackendsFileValidationAndRequirements() throws {
        let temp = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try FileManager.default.createDirectory(at: temp, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: temp) }
        let file = temp.appendingPathComponent("overrides.json")

        try GameGraphicsBackendCodec.write([814380: .neptune], to: file)
        do {
            try withPackagedRuntime(["--graphics-backend", "venus", "--game-graphics-backends", file.path]) { _ in
                XCTFail("D3DMetal override without framework should fail")
            }
        } catch let error as RuntimeError {
            XCTAssertEqual(error.description, "Neptune is not available: D3DMetal framework path is not configured")
        }

        try GameGraphicsBackendCodec.write([782330: .venus], to: file)
        try withPackagedRuntime(["--graphics-backend", "venus", "--game-graphics-backends", file.path]) { options in
            XCTAssertEqual(options.gameGraphicsBackends, [782330: .venus])
        }

        if let framework = try? externalFramework() {
            try GameGraphicsBackendCodec.write([814380: .neptune, 1091500: .automatic], to: file)
            try withPackagedRuntime([
                "--graphics-backend", "venus",
                "--d3dmetal-framework", framework.path,
                "--game-graphics-backends", file.path,
            ]) { options in
                XCTAssertEqual(options.gameGraphicsBackends, [814380: .neptune, 1091500: .automatic])
                XCTAssertTrue(options.availableBackends.contains(.neptune))
            }
        }
    }
}
