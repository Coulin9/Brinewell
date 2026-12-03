import CryptoKit
import Darwin
import Foundation
import XCTest
@testable import BrinewellCore

final class AppUpdateTests: XCTestCase {
    private func makeTempDir() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("brinewell-update-test-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        addTeardownBlock { try? FileManager.default.removeItem(at: dir) }
        return dir
    }

    private func makeManifest(
        version: String = "0.3.2",
        build: Int = 8,
        channel: String = "stable",
        minimumMacOS: String = "26.0",
        assetName: String = "Brinewell-0.3.2.dmg",
        assetURL: String = "https://github.com/Coulin9/Brinewell/releases/download/v0.3.2/Brinewell-0.3.2.dmg",
        size: Int64 = 1024,
        sha256: String = String(repeating: "a", count: 64),
        releaseNotesURL: String = "https://github.com/Coulin9/Brinewell/releases/tag/v0.3.2",
        releaseNotes: [String: String] = ["en": "English notes", "zh-Hans": "中文说明"]
    ) -> AppUpdateManifest {
        AppUpdateManifest(
            schemaVersion: 1,
            channel: channel,
            version: version,
            build: build,
            publishedAt: "2026-12-10T08:00:00Z",
            minimumMacOS: minimumMacOS,
            releaseNotesURL: releaseNotesURL,
            releaseNotes: releaseNotes,
            asset: AppUpdateAsset(name: assetName, url: assetURL, size: size, sha256: sha256)
        )
    }

    // MARK: - Version & OS Comparison

    func testVersionParsingAndComparison() {
        let v031_7 = AppVersion.parse(shortVersion: "0.3.1", build: "7")
        let v031_8 = AppVersion.parse(shortVersion: "v0.3.1", build: "8")
        let v032_1 = AppVersion.parse(shortVersion: "0.3.2", build: "1")
        let v04_0 = AppVersion.parse(shortVersion: "0.4")

        XCTAssertNotNil(v031_7)
        XCTAssertNotNil(v031_8)
        XCTAssertNotNil(v032_1)
        XCTAssertEqual(v04_0, AppVersion(major: 0, minor: 4, patch: 0, build: 0))
        XCTAssertEqual(v031_7?.displayString, "0.3.1 (7)")

        XCTAssertLessThan(v031_7!, v031_8!)
        XCTAssertLessThan(v031_8!, v032_1!)
        XCTAssertLessThan(v032_1!, v04_0!)

        XCTAssertNil(AppVersion.parse(shortVersion: "0.3.1-beta.1", build: "7"))
        XCTAssertNil(AppVersion.parse(shortVersion: "1", build: "1"))
        XCTAssertNil(AppVersion.parse(shortVersion: "0.3.1", build: "-1"))
        XCTAssertNil(AppVersion.parse(shortVersion: "", build: "1"))

        let req26 = OSVersionRequirement.parse("26.0")!
        let req27 = OSVersionRequirement.parse("27.0")!
        XCTAssertTrue(req26.isSatisfied(by: OSVersionRequirement(major: 26, minor: 2, patch: 0)))
        XCTAssertFalse(req27.isSatisfied(by: OSVersionRequirement(major: 26, minor: 2, patch: 0)))
    }

    // MARK: - Manifest Signing, Verification & URL Allowlist

    func testManifestSigningVerificationAndTamperRejection() throws {
        let key1 = Curve25519.Signing.PrivateKey()
        let key2 = Curve25519.Signing.PrivateKey()
        let pub1 = key1.publicKey.rawRepresentation.base64EncodedString()
        let pub2 = key2.publicKey.rawRepresentation.base64EncodedString()

        let manifest = makeManifest()
        let signed = try AppUpdateManifestVerifier.signEnvelope(manifest: manifest, keyID: "k1", privateKey: key1)

        let verifier = AppUpdateManifestVerifier(trustedPublicKeys: ["k1": pub1, "k2": pub2])
        let decoded = try verifier.verifyAndDecode(signed)
        XCTAssertEqual(decoded, manifest)
        XCTAssertEqual(decoded.localizedReleaseNotes(preferredLanguages: ["zh-Hans-CN", "en-US"]), "中文说明")
        XCTAssertEqual(decoded.localizedReleaseNotes(preferredLanguages: ["en-US", "zh-Hans"]), "English notes")

        // Key rotation: second key in trusted map verifies cleanly.
        let signed2 = try AppUpdateManifestVerifier.signEnvelope(manifest: manifest, keyID: "k2", privateKey: key2)
        XCTAssertEqual(try verifier.verifyAndDecode(signed2), manifest)

        // Unknown keyID rejected.
        let signedUnknown = try AppUpdateManifestVerifier.signEnvelope(manifest: manifest, keyID: "k3", privateKey: key2)
        XCTAssertThrowsError(try verifier.verifyAndDecode(signedUnknown)) { error in
            XCTAssertEqual(error as? AppUpdateManifestError, .untrustedKey("k3"))
        }

        // Tampered payload rejected before JSON decoding.
        var envelope = try JSONDecoder().decode(AppUpdateEnvelope.self, from: signed)
        var tamperedPayload = Data(base64Encoded: envelope.payload)!
        tamperedPayload[0] ^= 0xFF
        envelope = AppUpdateEnvelope(
            schemaVersion: 1,
            keyID: envelope.keyID,
            payload: tamperedPayload.base64EncodedString(),
            signature: envelope.signature
        )
        let tamperedData = try JSONEncoder().encode(envelope)
        XCTAssertThrowsError(try verifier.verifyAndDecode(tamperedData)) { error in
            XCTAssertEqual(error as? AppUpdateManifestError, .invalidSignature)
        }

        // Non-stable channel rejected.
        let betaSigned = try AppUpdateManifestVerifier.signEnvelope(
            manifest: makeManifest(channel: "beta"),
            keyID: "k1",
            privateKey: key1
        )
        XCTAssertThrowsError(try verifier.verifyAndDecode(betaSigned)) { error in
            XCTAssertEqual(error as? AppUpdateManifestError, .unsupportedChannel("beta"))
        }

        // Disallowed URL rejected.
        let evilSigned = try AppUpdateManifestVerifier.signEnvelope(
            manifest: makeManifest(assetURL: "https://evil.example.com/Brinewell-0.3.2.dmg"),
            keyID: "k1",
            privateKey: key1
        )
        XCTAssertThrowsError(try verifier.verifyAndDecode(evilSigned)) { error in
            guard case .disallowedURL = error as? AppUpdateManifestError else {
                return XCTFail("Expected disallowedURL, got \(error)")
            }
        }

        // Path traversal asset filename rejected.
        let traversalSigned = try AppUpdateManifestVerifier.signEnvelope(
            manifest: makeManifest(assetName: "../Brinewell-0.3.2.dmg"),
            keyID: "k1",
            privateKey: key1
        )
        XCTAssertThrowsError(try verifier.verifyAndDecode(traversalSigned)) { error in
            guard case .invalidManifest = error as? AppUpdateManifestError else {
                return XCTFail("Expected invalidManifest, got \(error)")
            }
        }
    }

    func testAllowedURLValidation() {
        XCTAssertTrue(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "https://github.com/Coulin9/Brinewell/releases/latest/download/update.json")!
        ))
        XCTAssertTrue(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "https://release-assets.githubusercontent.com/github-production-release-asset/123")!
        ))
        XCTAssertFalse(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "http://github.com/Coulin9/Brinewell/releases/latest/download/update.json")!
        ))
        XCTAssertFalse(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "https://user:pass@github.com/Coulin9/Brinewell")!
        ))
        XCTAssertFalse(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "https://githubusercontent.com/file")!
        ))
        XCTAssertFalse(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "https://evil-github.com/file")!
        ))
        let localOrigin = URL(string: "http://127.0.0.1:8765/update.json")!
        XCTAssertTrue(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "http://127.0.0.1:8765/Brinewell-0.3.2.dmg")!,
            customFeedOrigin: localOrigin
        ))
        XCTAssertFalse(AppUpdateManifestVerifier.isAllowedURL(
            URL(string: "http://127.0.0.1:9999/Brinewell-0.3.2.dmg")!,
            customFeedOrigin: localOrigin
        ))
    }

    // MARK: - Preferences & Install Result

    func testPreferencesAndInstallResultRoundTrip() throws {
        let suiteName = "org.brinewell.test.updates.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        addTeardownBlock { UserDefaults.standard.removePersistentDomain(forName: suiteName) }

        let prefs = AppUpdatePreferences(defaults: defaults, checkInterval: 3600)
        XCTAssertTrue(prefs.automaticallyChecksForUpdates)
        XCTAssertTrue(prefs.shouldPerformAutomaticCheck(now: Date(timeIntervalSince1970: 1000)))

        prefs.lastCheckDate = Date(timeIntervalSince1970: 1000)
        XCTAssertFalse(prefs.shouldPerformAutomaticCheck(now: Date(timeIntervalSince1970: 2000)))
        XCTAssertTrue(prefs.shouldPerformAutomaticCheck(now: Date(timeIntervalSince1970: 5000)))

        prefs.automaticallyChecksForUpdates = false
        XCTAssertFalse(prefs.shouldPerformAutomaticCheck(now: Date(timeIntervalSince1970: 99999)))

        let v032 = AppVersion(major: 0, minor: 3, patch: 2, build: 8)
        let v033 = AppVersion(major: 0, minor: 3, patch: 3, build: 9)
        prefs.skip(v032)
        XCTAssertTrue(prefs.isSkipped(v032))
        XCTAssertFalse(prefs.isSkipped(v033))

        let dir = try makeTempDir()
        let resultURL = dir.appendingPathComponent("result.json")
        let result = AppUpdateInstallResult(status: .succeeded, targetVersion: "0.3.2", targetBuild: 8)
        try result.write(to: resultURL)
        let consumed = AppUpdateInstallResult.consume(at: resultURL)
        XCTAssertEqual(consumed?.status, .succeeded)
        XCTAssertEqual(consumed?.targetVersion, "0.3.2")
        XCTAssertEqual(consumed?.targetBuild, 8)
        XCTAssertNil(AppUpdateInstallResult.consume(at: resultURL))
    }

    // MARK: - Client Check, Resumable Download, Redirect & Proxy Config

    func testProxyConfigurationSelection() {
        let feedURL = AppUpdateManifestVerifier.defaultFeedURL
        let direct = AppUpdateClient.makeSessionConfiguration(for: feedURL, network: VMNetworkConfiguration())
        XCTAssertTrue(direct.proxyConfigurations.isEmpty)

        let socks = AppUpdateClient.makeSessionConfiguration(
            for: feedURL,
            network: VMNetworkConfiguration(proxyEnabled: true, proxyURL: "socks5://127.0.0.1:7890")
        )
        XCTAssertEqual(socks.proxyConfigurations.count, 1)

        let httpAuth = AppUpdateClient.makeSessionConfiguration(
            for: feedURL,
            network: VMNetworkConfiguration(proxyEnabled: true, proxyURL: "http://user:pass@127.0.0.1:7897")
        )
        XCTAssertEqual(httpAuth.proxyConfigurations.count, 1)

        // Loopback test feeds must bypass configured proxies.
        let loopback = AppUpdateClient.makeSessionConfiguration(
            for: URL(string: "http://127.0.0.1:8765/update.json")!,
            network: VMNetworkConfiguration(proxyEnabled: true, proxyURL: "socks5://127.0.0.1:7890")
        )
        XCTAssertTrue(loopback.proxyConfigurations.isEmpty)
    }

    func testClientCheckAndResumableDownload() async throws {
        let dir = try makeTempDir()
        let key = Curve25519.Signing.PrivateKey()
        let pub = key.publicKey.rawRepresentation.base64EncodedString()

        let payload = Data((0..<4096).map { UInt8($0 & 0xFF) })
        let payloadSHA = SHA256.hash(data: payload).map { String(format: "%02x", $0) }.joined()
        let assetURL = "https://github.com/Coulin9/Brinewell/releases/download/v0.3.2/Brinewell-0.3.2.dmg"
        let manifest = makeManifest(version: "0.3.2", build: 8, assetURL: assetURL, size: Int64(payload.count), sha256: payloadSHA)
        let envelopeData = try AppUpdateManifestVerifier.signEnvelope(manifest: manifest, keyID: "k1", privateKey: key)

        let rangeObserved = LockBox<String?>(nil)
        MockUpdateURLProtocol.handler = { request in
            let url = request.url!
            if url.path.hasSuffix("/update.json") {
                let response = HTTPURLResponse(url: url, statusCode: 200, httpVersion: nil, headerFields: ["Content-Type": "application/json"])!
                return (response, envelopeData)
            }
            if url.path.hasSuffix("/Brinewell-0.3.2.dmg") {
                if let range = request.value(forHTTPHeaderField: "Range"), range == "bytes=1024-" {
                    rangeObserved.set(range)
                    let slice = payload.subdata(in: 1024..<payload.count)
                    let response = HTTPURLResponse(
                        url: url,
                        statusCode: 206,
                        httpVersion: nil,
                        headerFields: [
                            "Content-Range": "bytes 1024-\(payload.count - 1)/\(payload.count)",
                            "Content-Length": "\(slice.count)",
                            "ETag": "\"v032\"",
                        ]
                    )!
                    return (response, slice)
                }
                let response = HTTPURLResponse(
                    url: url,
                    statusCode: 200,
                    httpVersion: nil,
                    headerFields: [
                        "Content-Length": "\(payload.count)",
                        "ETag": "\"v032\"",
                    ]
                )!
                return (response, payload)
            }
            let response = HTTPURLResponse(url: url, statusCode: 404, httpVersion: nil, headerFields: nil)!
            return (response, Data())
        }
        defer { MockUpdateURLProtocol.handler = nil }

        let client = AppUpdateClient(trustedPublicKeys: ["k1": pub]) { _, _ in
            let config = URLSessionConfiguration.ephemeral
            config.protocolClasses = [MockUpdateURLProtocol.self]
            return config
        }

        // Update available when local is older.
        let available = try await client.checkForUpdates(
            currentVersion: AppVersion(major: 0, minor: 3, patch: 1, build: 7),
            currentOS: OSVersionRequirement(major: 26, minor: 2)
        )
        XCTAssertEqual(available, .updateAvailable(current: AppVersion(major: 0, minor: 3, patch: 1, build: 7), manifest: manifest))

        // Up to date when local equals or exceeds remote (anti-downgrade).
        let same = try await client.checkForUpdates(
            currentVersion: AppVersion(major: 0, minor: 3, patch: 2, build: 8),
            currentOS: OSVersionRequirement(major: 26, minor: 2)
        )
        XCTAssertEqual(same, .upToDate(current: AppVersion(major: 0, minor: 3, patch: 2, build: 8), latest: manifest))

        let newer = try await client.checkForUpdates(
            currentVersion: AppVersion(major: 0, minor: 4, patch: 0, build: 1),
            currentOS: OSVersionRequirement(major: 26, minor: 2)
        )
        XCTAssertEqual(newer, .upToDate(current: AppVersion(major: 0, minor: 4, patch: 0, build: 1), latest: manifest))

        // Unsupported OS when host is older than minimumMacOS.
        let unsupported = try await client.checkForUpdates(
            currentVersion: AppVersion(major: 0, minor: 3, patch: 1, build: 7),
            currentOS: OSVersionRequirement(major: 25, minor: 0)
        )
        XCTAssertEqual(
            unsupported,
            .unsupportedOS(
                current: AppVersion(major: 0, minor: 3, patch: 1, build: 7),
                manifest: manifest,
                requiredOS: OSVersionRequirement(major: 26, minor: 0)
            )
        )

        // Pre-seed partial file + sidecar metadata and verify Range 206 resume.
        let dest = dir.appendingPathComponent("Brinewell-0.3.2.dmg")
        try payload.prefix(1024).write(to: dest)
        let meta = """
        {"url":"\(assetURL)","size":\(payload.count),"sha256":"\(payloadSHA)","etag":"\\"v032\\"","lastModified":null}
        """
        try Data(meta.utf8).write(to: dest.appendingPathExtension("meta.json"))

        let downloaded = try await client.downloadAsset(for: manifest, to: dest) { _, _ in }
        XCTAssertEqual(downloaded, dest)
        XCTAssertEqual(rangeObserved.get(), "bytes=1024-")
        XCTAssertEqual(try Data(contentsOf: dest), payload)

        // Checksum mismatch removes corrupted file.
        let badManifest = makeManifest(
            version: "0.3.2",
            build: 8,
            assetURL: assetURL,
            size: Int64(payload.count),
            sha256: String(repeating: "f", count: 64)
        )
        let badDest = dir.appendingPathComponent("corrupt.dmg")
        do {
            _ = try await client.downloadAsset(for: badManifest, to: badDest) { _, _ in }
            XCTFail("Expected checksumMismatch")
        } catch let error as AppUpdateClientError {
            XCTAssertEqual(error, .checksumMismatch)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: badDest.path))
    }

    // MARK: - Stager & Real DMG Extraction + Validation

    private func buildSignedFixtureApp(
        at appURL: URL,
        shortVersion: String,
        build: String,
        includeHypervisorEntitlement: Bool = true
    ) throws {
        let fm = FileManager.default
        let macos = appURL.appendingPathComponent("Contents/MacOS", isDirectory: true)
        let helpers = appURL.appendingPathComponent("Contents/Helpers", isDirectory: true)
        let runtime = appURL.appendingPathComponent("Contents/Resources/Runtime", isDirectory: true)
        let frameworks = appURL.appendingPathComponent("Contents/Frameworks", isDirectory: true)
        for dir in [macos, helpers, runtime, frameworks] {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }

        let plist: [String: Any] = [
            "CFBundleIdentifier": "org.brinewell.Brinewell",
            "CFBundleExecutable": "Brinewell",
            "CFBundleName": "Brinewell",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": shortVersion,
            "CFBundleVersion": build,
            "LSMinimumSystemVersion": "26.0",
        ]
        let plistData = try PropertyListSerialization.data(fromPropertyList: plist, format: .xml, options: 0)
        try plistData.write(to: appURL.appendingPathComponent("Contents/Info.plist"))

        // Copy a tiny signed system executable (/usr/bin/true) as fixture Mach-O binaries.
        let trueBinary = URL(fileURLWithPath: "/usr/bin/true")
        for rel in [
            "Contents/MacOS/Brinewell",
            "Contents/MacOS/brinewell-vm",
            "Contents/Helpers/virgl_render_server",
            "Contents/Helpers/brinewell-updater",
            "Contents/Resources/Runtime/gvproxy",
            "Contents/Frameworks/libkrun.1.dylib",
            "Contents/Frameworks/libvirglrenderer.1.dylib",
            "Contents/Frameworks/libvulkan_kosmickrisp.dylib",
        ] {
            let dest = appURL.appendingPathComponent(rel)
            try fm.copyItem(at: trueBinary, to: dest)
            try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: dest.path)
        }
        for rel in [
            "Contents/Resources/Runtime/Image",
            "Contents/Resources/Runtime/initramfs.cpio.gz",
            "Contents/Resources/Runtime/brinewell-layer.img",
        ] {
            try Data("fixture".utf8).write(to: appURL.appendingPathComponent(rel))
        }

        let entitlementsURL = appURL.deletingLastPathComponent().appendingPathComponent("ent-\(UUID().uuidString).plist")
        defer { try? fm.removeItem(at: entitlementsURL) }
        let entXML = includeHypervisorEntitlement
            ? """
            <?xml version="1.0" encoding="UTF-8"?>
            <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
            <plist version="1.0"><dict><key>com.apple.security.hypervisor</key><true/></dict></plist>
            """
            : """
            <?xml version="1.0" encoding="UTF-8"?>
            <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
            <plist version="1.0"><dict/></plist>
            """
        try Data(entXML.utf8).write(to: entitlementsURL)

        let codesign = URL(fileURLWithPath: "/usr/bin/codesign")
        for component in [
            "Contents/Frameworks/libkrun.1.dylib",
            "Contents/Frameworks/libvirglrenderer.1.dylib",
            "Contents/Frameworks/libvulkan_kosmickrisp.dylib",
            "Contents/Helpers/virgl_render_server",
            "Contents/Helpers/brinewell-updater",
            "Contents/Resources/Runtime/gvproxy",
        ] {
            let res = try D3DMetalInstaller.defaultProcessRunner(codesign, ["--force", "--sign", "-", appURL.appendingPathComponent(component).path], nil)
            XCTAssertEqual(res.exitCode, 0, String(decoding: res.stderr, as: UTF8.self))
        }
        let signVM = try D3DMetalInstaller.defaultProcessRunner(
            codesign,
            ["--force", "--sign", "-", "--entitlements", entitlementsURL.path, appURL.appendingPathComponent("Contents/MacOS/brinewell-vm").path],
            nil
        )
        XCTAssertEqual(signVM.exitCode, 0, String(decoding: signVM.stderr, as: UTF8.self))
        let signApp = try D3DMetalInstaller.defaultProcessRunner(
            codesign,
            ["--force", "--sign", "-", "--entitlements", entitlementsURL.path, appURL.path],
            nil
        )
        XCTAssertEqual(signApp.exitCode, 0, String(decoding: signApp.stderr, as: UTF8.self))
    }

    private func createDMG(containing appURL: URL, at dmgURL: URL) throws {
        let stagingDir = appURL.deletingLastPathComponent().appendingPathComponent("dmg-src-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: stagingDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: stagingDir) }
        try FileManager.default.copyItem(at: appURL, to: stagingDir.appendingPathComponent("Brinewell.app"))
        let res = try D3DMetalInstaller.defaultProcessRunner(
            URL(fileURLWithPath: "/usr/bin/hdiutil"),
            ["create", "-quiet", "-fs", "HFS+", "-volname", "Brinewell", "-format", "UDZO", "-srcfolder", stagingDir.path, dmgURL.path],
            nil
        )
        XCTAssertEqual(res.exitCode, 0, String(decoding: res.stderr, as: UTF8.self))
    }

    func testStagerWithRealDMGAndSecurityChecks() async throws {
        let dir = try makeTempDir()
        let installDir = dir.appendingPathComponent("Applications", isDirectory: true)
        try FileManager.default.createDirectory(at: installDir, withIntermediateDirectories: true)
        let installedApp = installDir.appendingPathComponent("Brinewell.app", isDirectory: true)
        try buildSignedFixtureApp(at: installedApp, shortVersion: "0.3.1", build: "7")

        let newApp = dir.appendingPathComponent("new/Brinewell.app", isDirectory: true)
        try buildSignedFixtureApp(at: newApp, shortVersion: "0.3.2", build: "8")
        let dmgURL = dir.appendingPathComponent("Brinewell-0.3.2.dmg")
        try createDMG(containing: newApp, at: dmgURL)

        let manifest = makeManifest(version: "0.3.2", build: 8)
        let stager = AppUpdateStager()
        let staged = try await stager.stageUpdate(
            from: dmgURL,
            expectedManifest: manifest,
            targetBundleURL: installedApp,
            currentOS: OSVersionRequirement(major: 26, minor: 2)
        )
        XCTAssertTrue(FileManager.default.fileExists(atPath: staged.stagedBundleURL.path))
        XCTAssertEqual(staged.stagedBundleURL.deletingLastPathComponent().standardizedFileURL, installDir.standardizedFileURL)
        XCTAssertTrue(staged.stagedBundleURL.lastPathComponent.hasPrefix(AppUpdateStager.stagedPrefix))

        // Cleanup preserves specified bundle and removes stale ones.
        let orphan = installDir.appendingPathComponent("\(AppUpdateStager.stagedPrefix)orphan.app", isDirectory: true)
        try FileManager.default.createDirectory(at: orphan, withIntermediateDirectories: true)
        AppUpdateStager.cleanupStaleStagedBundles(nextTo: installedApp, preserving: staged.stagedBundleURL)
        XCTAssertFalse(FileManager.default.fileExists(atPath: orphan.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: staged.stagedBundleURL.path))

        // Version mismatch inside DMG rejected.
        let wrongManifest = makeManifest(version: "0.3.9", build: 99)
        do {
            _ = try await stager.stageUpdate(from: dmgURL, expectedManifest: wrongManifest, targetBundleURL: installedApp)
            XCTFail("Expected verificationFailed")
        } catch let error as AppUpdateStagerError {
            guard case .verificationFailed = error else { return XCTFail("Unexpected error: \(error)") }
        }

        // Missing hypervisor entitlement rejected.
        let noEntApp = dir.appendingPathComponent("noent/Brinewell.app", isDirectory: true)
        try buildSignedFixtureApp(at: noEntApp, shortVersion: "0.3.2", build: "8", includeHypervisorEntitlement: false)
        let noEntDMG = dir.appendingPathComponent("Brinewell-noent.dmg")
        try createDMG(containing: noEntApp, at: noEntDMG)
        do {
            _ = try await stager.stageUpdate(from: noEntDMG, expectedManifest: manifest, targetBundleURL: installedApp)
            XCTFail("Expected verificationFailed for missing hypervisor entitlement")
        } catch let error as AppUpdateStagerError {
            guard case .verificationFailed = error else { return XCTFail("Unexpected error: \(error)") }
        }

        // Escaping symlink inside bundle rejected.
        let symlinkApp = dir.appendingPathComponent("symlink/Brinewell.app", isDirectory: true)
        try buildSignedFixtureApp(at: symlinkApp, shortVersion: "0.3.2", build: "8")
        try FileManager.default.createSymbolicLink(
            atPath: symlinkApp.appendingPathComponent("Contents/escape").path,
            withDestinationPath: "../../../etc/passwd"
        )
        XCTAssertThrowsError(try stager.validateBundleTree(at: symlinkApp)) { error in
            guard case .invalidBundle = error as? AppUpdateStagerError else {
                return XCTFail("Unexpected error: \(error)")
            }
        }
    }

    func testSuppressionAndInstallabilityGuards() throws {
        let dir = try makeTempDir()
        let app = dir.appendingPathComponent("Brinewell.app", isDirectory: true)
        try FileManager.default.createDirectory(at: app, withIntermediateDirectories: true)

        XCTAssertTrue(AppUpdateStager.evaluateInstallability(bundleURL: app).canInstallInPlace)
        XCTAssertTrue(AppUpdateStager.shouldSuppressAutomaticCheck(
            bundleURL: app,
            arguments: ["Brinewell", "--start-vm"],
            environment: [:]
        ))
        XCTAssertTrue(AppUpdateStager.shouldSuppressAutomaticCheck(
            bundleURL: app,
            arguments: ["Brinewell"],
            environment: ["BRINEWELL_DISABLE_AUTO_UPDATE": "1"]
        ))
        XCTAssertFalse(AppUpdateStager.shouldSuppressAutomaticCheck(
            bundleURL: app,
            arguments: ["Brinewell"],
            environment: [:]
        ))

        // Local repo checkout build/Brinewell.app suppresses automatic check unless feed override is set.
        let repo = dir.appendingPathComponent("repo", isDirectory: true)
        let repoApp = repo.appendingPathComponent("build/Brinewell.app", isDirectory: true)
        try FileManager.default.createDirectory(at: repoApp, withIntermediateDirectories: true)
        try Data().write(to: repo.appendingPathComponent("Package.swift"))
        try Data().write(to: repo.appendingPathComponent("Info.plist"))
        XCTAssertTrue(AppUpdateStager.shouldSuppressAutomaticCheck(
            bundleURL: repoApp,
            arguments: ["Brinewell"],
            environment: [:]
        ))
        XCTAssertFalse(AppUpdateStager.shouldSuppressAutomaticCheck(
            bundleURL: repoApp,
            arguments: ["Brinewell"],
            environment: ["BRINEWELL_UPDATE_FEED_URL": "http://127.0.0.1:8765/update.json"]
        ))

        // AppTranslocation path detected cleanly.
        let translocated = dir.appendingPathComponent("AppTranslocation/UUID/d/Brinewell.app", isDirectory: true)
        try FileManager.default.createDirectory(at: translocated, withIntermediateDirectories: true)
        if case .appTranslocated = AppUpdateStager.evaluateInstallability(bundleURL: translocated) {
            // expected
        } else {
            XCTFail("Expected appTranslocated installability")
        }
    }

    // MARK: - End-to-End brinewell-updater Atomic Swap & Failure Rollback

    func testUpdaterExecutableAtomicSwapAndCleanup() throws {
        // Locate the built brinewell-updater executable next to the test bundle or via build products.
        let testBundleURL = Bundle(for: type(of: self)).bundleURL
        let binDir = testBundleURL.deletingLastPathComponent()
        let updaterURL = binDir.appendingPathComponent("brinewell-updater")
        guard FileManager.default.isExecutableFile(atPath: updaterURL.path) else {
            throw XCTSkip("brinewell-updater not built alongside test products at \(updaterURL.path)")
        }

        let dir = try makeTempDir()
        let installDir = dir.appendingPathComponent("Applications", isDirectory: true)
        try FileManager.default.createDirectory(at: installDir, withIntermediateDirectories: true)

        let targetApp = installDir.appendingPathComponent("Brinewell.app", isDirectory: true)
        let stagedApp = installDir.appendingPathComponent("\(AppUpdateStager.stagedPrefix)test.app", isDirectory: true)
        try buildSignedFixtureApp(at: targetApp, shortVersion: "0.3.1", build: "7")
        try Data("old-marker".utf8).write(to: targetApp.appendingPathComponent("Contents/marker"))
        try buildSignedFixtureApp(at: stagedApp, shortVersion: "0.3.2", build: "8")
        try Data("new-marker".utf8).write(to: stagedApp.appendingPathComponent("Contents/marker"))

        let dmgFile = dir.appendingPathComponent("Brinewell-0.3.2.dmg")
        try Data("dmg".utf8).write(to: dmgFile)
        try Data("{}".utf8).write(to: dmgFile.appendingPathExtension("meta.json"))
        let resultFile = dir.appendingPathComponent("last-update-result.json")

        let runnerDir = dir.appendingPathComponent("runner-e2e", isDirectory: true)
        try FileManager.default.createDirectory(at: runnerDir, withIntermediateDirectories: true)
        let helperCopy = runnerDir.appendingPathComponent("brinewell-updater")
        try FileManager.default.copyItem(at: updaterURL, to: helperCopy)

        // Spawn a brief dummy parent process so kqueue EVFILT_PROC exit waiting is exercised.
        let parent = Process()
        parent.executableURL = URL(fileURLWithPath: "/bin/sleep")
        parent.arguments = ["0.2"]
        try parent.run()

        let helper = Process()
        helper.executableURL = helperCopy
        helper.arguments = [
            "--parent-pid", String(parent.processIdentifier),
            "--target", targetApp.path,
            "--staged", stagedApp.path,
            "--expected-version", "0.3.2",
            "--expected-build", "8",
            "--result-file", resultFile.path,
            "--cleanup-dmg", dmgFile.path,
            "--cleanup-self-dir", runnerDir.path,
            "--no-lsregister",
        ]
        try helper.run()
        parent.waitUntilExit()
        helper.waitUntilExit()
        XCTAssertEqual(helper.terminationStatus, 0)

        // Target now holds the new version and marker; old bundle & staged path are completely gone.
        XCTAssertEqual(try Data(contentsOf: targetApp.appendingPathComponent("Contents/marker")), Data("new-marker".utf8))
        XCTAssertFalse(FileManager.default.fileExists(atPath: stagedApp.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: dmgFile.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: dmgFile.appendingPathExtension("meta.json").path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: runnerDir.path))
        let remainingApps = try FileManager.default.contentsOfDirectory(atPath: installDir.path)
        XCTAssertEqual(remainingApps, ["Brinewell.app"])

        let result = AppUpdateInstallResult.consume(at: resultFile)
        XCTAssertEqual(result?.status, .succeeded)
        XCTAssertEqual(result?.targetVersion, "0.3.2")
        XCTAssertEqual(result?.targetBuild, 8)

        // Failure case: mismatched expected version leaves target untouched and records failure.
        let badStaged = installDir.appendingPathComponent("\(AppUpdateStager.stagedPrefix)bad.app", isDirectory: true)
        try buildSignedFixtureApp(at: badStaged, shortVersion: "0.3.3", build: "9")
        let failHelper = Process()
        failHelper.executableURL = updaterURL
        failHelper.arguments = [
            "--parent-pid", "0",
            "--target", targetApp.path,
            "--staged", badStaged.path,
            "--expected-version", "0.3.9",
            "--expected-build", "99",
            "--result-file", resultFile.path,
            "--no-lsregister",
        ]
        try failHelper.run()
        failHelper.waitUntilExit()
        XCTAssertNotEqual(failHelper.terminationStatus, 0)
        XCTAssertEqual(try Data(contentsOf: targetApp.appendingPathComponent("Contents/marker")), Data("new-marker".utf8))
        XCTAssertFalse(FileManager.default.fileExists(atPath: badStaged.path))
        let failResult = AppUpdateInstallResult.consume(at: resultFile)
        XCTAssertEqual(failResult?.status, .failed)
    }
}

private final class LockBox<T>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: T
    init(_ value: T) { self.value = value }
    func set(_ newValue: T) { lock.withLock { value = newValue } }
    func get() -> T { lock.withLock { value } }
}

private final class MockUpdateURLProtocol: URLProtocol {
    nonisolated(unsafe) static var handler: ((URLRequest) throws -> (HTTPURLResponse, Data))?

    override class func canInit(with request: URLRequest) -> Bool { true }
    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        guard let handler = Self.handler else {
            client?.urlProtocol(self, didFailWithError: URLError(.badServerResponse))
            return
        }
        do {
            let (response, data) = try handler(request)
            client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            if !data.isEmpty {
                client?.urlProtocol(self, didLoad: data)
            }
            client?.urlProtocolDidFinishLoading(self)
        } catch {
            client?.urlProtocol(self, didFailWithError: error)
        }
    }

    override func stopLoading() {}
}
