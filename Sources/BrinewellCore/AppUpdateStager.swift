import Darwin
import Foundation

public enum AppUpdateStage: String, Sendable, Equatable {
    case mounting
    case extracting
    case verifying
    case staging
}

public enum AppUpdateInstallability: Sendable, Equatable {
    case installable(targetBundleURL: URL)
    case readOnlyVolume(targetBundleURL: URL)
    case appTranslocated(targetBundleURL: URL)
    case notWritable(targetBundleURL: URL)
    case invalidBundleLocation(String)

    public var canInstallInPlace: Bool {
        if case .installable = self { return true }
        return false
    }
}

public struct StagedAppUpdate: Sendable, Equatable {
    public let manifest: AppUpdateManifest
    public let version: AppVersion
    public let targetBundleURL: URL
    public let stagedBundleURL: URL
    public let dmgURL: URL

    public init(
        manifest: AppUpdateManifest,
        version: AppVersion,
        targetBundleURL: URL,
        stagedBundleURL: URL,
        dmgURL: URL
    ) {
        self.manifest = manifest
        self.version = version
        self.targetBundleURL = targetBundleURL
        self.stagedBundleURL = stagedBundleURL
        self.dmgURL = dmgURL
    }
}

public enum AppUpdateStagerError: LocalizedError, Sendable, Equatable {
    case notInstallable(AppUpdateInstallability)
    case unsupportedArchive(String)
    case mountFailed(String)
    case appNotFound
    case ambiguousAppBundle
    case invalidBundle(String)
    case bundleTooLarge(Int64)
    case copyFailed(String)
    case verificationFailed(String)
    case cancelled

    public var errorDescription: String? {
        switch self {
        case .notInstallable(.readOnlyVolume):
            return String(localized: "Brinewell is running from a read-only disk image. Move Brinewell to Applications before updating automatically.")
        case .notInstallable(.appTranslocated):
            return String(localized: "Brinewell is running from a temporary App Translocation path. Move Brinewell to Applications and reopen it first.")
        case .notInstallable(.notWritable):
            return String(localized: "Brinewell does not have permission to replace the installed application automatically.")
        case .notInstallable(.invalidBundleLocation(let reason)):
            return String(localized: "Cannot update this installation automatically: \(reason)")
        case .notInstallable(.installable):
            return String(localized: "Cannot update this installation automatically.")
        case .unsupportedArchive(let path):
            return String(localized: "Unsupported update package: \(path)")
        case .mountFailed(let detail):
            return String(localized: "Could not open the downloaded update image: \(detail)")
        case .appNotFound:
            return String(localized: "Brinewell.app was not found inside the update disk image.")
        case .ambiguousAppBundle:
            return String(localized: "Multiple Brinewell.app bundles were found inside the update disk image.")
        case .invalidBundle(let detail):
            return String(localized: "The downloaded application bundle is invalid: \(detail)")
        case .bundleTooLarge(let bytes):
            return String(localized: "The extracted application exceeds the size limit (\(bytes) bytes).")
        case .copyFailed(let detail):
            return String(localized: "Could not prepare the update on disk: \(detail)")
        case .verificationFailed(let detail):
            return String(localized: "The downloaded application failed verification: \(detail)")
        case .cancelled:
            return String(localized: "The update was cancelled.")
        }
    }
}

public typealias AppUpdateProcessRunner = @Sendable (_ executable: URL, _ arguments: [String], _ stdinData: Data?) throws -> (exitCode: Int32, stdout: Data, stderr: Data)

public struct AppUpdateStager: Sendable {
    public static let expectedBundleIdentifier = "org.brinewell.Brinewell"
    public static let expectedExecutableName = "Brinewell"
    public static let stagedPrefix = ".Brinewell.update-"
    public static let maximumBundleBytes: Int64 = 2 * 1024 * 1024 * 1024
    public static let requiredRuntimeRelativePaths: [String] = [
        "Contents/MacOS/Brinewell",
        "Contents/MacOS/brinewell-vm",
        "Contents/Helpers/virgl_render_server",
        "Contents/Helpers/brinewell-updater",
        "Contents/Resources/Runtime/Image",
        "Contents/Resources/Runtime/initramfs.cpio.gz",
        "Contents/Resources/Runtime/brinewell-layer.img",
        "Contents/Resources/Runtime/gvproxy",
        "Contents/Frameworks/libkrun.1.dylib",
        "Contents/Frameworks/libvirglrenderer.1.dylib",
        "Contents/Frameworks/libvulkan_kosmickrisp.dylib",
    ]

    private let processRunner: AppUpdateProcessRunner
    private let validateCodeSignature: Bool
    private let validateRuntimeLayout: Bool

    public init(
        processRunner: @escaping AppUpdateProcessRunner = D3DMetalInstaller.defaultProcessRunner,
        validateCodeSignature: Bool = true,
        validateRuntimeLayout: Bool = true
    ) {
        self.processRunner = processRunner
        self.validateCodeSignature = validateCodeSignature
        self.validateRuntimeLayout = validateRuntimeLayout
    }

    /// Evaluates whether the running `.app` bundle can be atomically replaced in place.
    public static func evaluateInstallability(bundleURL: URL) -> AppUpdateInstallability {
        let standardized = bundleURL.standardizedFileURL
        guard standardized.pathExtension == "app" else {
            return .invalidBundleLocation(standardized.path)
        }
        var info = stat()
        guard lstat(standardized.path, &info) == 0, (info.st_mode & S_IFMT) == S_IFDIR else {
            return .invalidBundleLocation(standardized.path)
        }
        let resolved = standardized.resolvingSymlinksInPath()
        if resolved.path.contains("/AppTranslocation/") || standardized.path.contains("/AppTranslocation/") {
            return .appTranslocated(targetBundleURL: standardized)
        }
        var fs = statfs()
        if statfs(resolved.path, &fs) == 0, (fs.f_flags & UInt32(MNT_RDONLY)) != 0 {
            return .readOnlyVolume(targetBundleURL: standardized)
        }
        let parent = standardized.deletingLastPathComponent()
        guard access(standardized.path, W_OK) == 0, access(parent.path, W_OK) == 0 else {
            return .notWritable(targetBundleURL: standardized)
        }
        return .installable(targetBundleURL: standardized)
    }

    /// Suppresses automatic startup checks during headless VM runs, explicit opt-outs,
    /// and local source-tree `build/Brinewell.app` development runs.
    public static func shouldSuppressAutomaticCheck(
        bundleURL: URL = Bundle.main.bundleURL,
        arguments: [String] = CommandLine.arguments,
        environment: [String: String] = ProcessInfo.processInfo.environment
    ) -> Bool {
        if arguments.dropFirst().contains("--start-vm") {
            return true
        }
        if let disabled = environment["BRINEWELL_DISABLE_AUTO_UPDATE"]?
            .trimmingCharacters(in: .whitespacesAndNewlines).lowercased(),
           ["1", "true", "yes", "on"].contains(disabled) {
            return true
        }
        // Allow automatic checks when an explicit test feed is configured.
        if let override = environment["BRINEWELL_UPDATE_FEED_URL"], !override.isEmpty {
            return false
        }
        let standardized = bundleURL.standardizedFileURL
        if standardized.pathExtension != "app" {
            return true
        }
        let parent = standardized.deletingLastPathComponent()
        if parent.lastPathComponent == "build" {
            let repoRoot = parent.deletingLastPathComponent()
            let fm = FileManager.default
            if fm.fileExists(atPath: repoRoot.appendingPathComponent("Package.swift").path),
               fm.fileExists(atPath: repoRoot.appendingPathComponent("Info.plist").path) {
                return true
            }
        }
        return false
    }

    /// Removes abandoned staging bundles left behind if a previous update crashed mid-preparation.
    public static func cleanupStaleStagedBundles(nextTo targetBundleURL: URL, preserving: URL? = nil) {
        let parent = targetBundleURL.standardizedFileURL.deletingLastPathComponent()
        guard access(parent.path, W_OK) == 0,
              let items = try? FileManager.default.contentsOfDirectory(
                at: parent, includingPropertiesForKeys: nil, options: []
              ) else {
            return
        }
        let keepPath = preserving?.standardizedFileURL.path
        for item in items where item.lastPathComponent.hasPrefix(stagedPrefix) && item.pathExtension == "app" {
            if item.standardizedFileURL.path == keepPath { continue }
            var info = stat()
            if lstat(item.path, &info) == 0, (info.st_mode & S_IFMT) == S_IFDIR {
                try? FileManager.default.removeItem(at: item)
            }
        }
    }

    /// Mounts the downloaded DMG privately, validates `Brinewell.app`, stages it on the target
    /// bundle's volume for atomic swap, and verifies the staged copy after copying.
    public func stageUpdate(
        from dmgURL: URL,
        expectedManifest: AppUpdateManifest,
        targetBundleURL: URL,
        currentOS: OSVersionRequirement = .current(),
        onStage: (@Sendable (AppUpdateStage) -> Void)? = nil
    ) async throws -> StagedAppUpdate {
        let installability = Self.evaluateInstallability(bundleURL: targetBundleURL)
        guard case .installable(let target) = installability else {
            throw AppUpdateStagerError.notInstallable(installability)
        }
        guard let expectedVersion = expectedManifest.appVersion else {
            throw AppUpdateStagerError.verificationFailed("Invalid target version in manifest.")
        }
        try checkCancellation()
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: dmgURL.path, isDirectory: &isDir),
              !isDir.boolValue,
              dmgURL.pathExtension.lowercased() == "dmg" else {
            throw AppUpdateStagerError.unsupportedArchive(dmgURL.path)
        }

        let job = fm.temporaryDirectory.appendingPathComponent("BrinewellUpdate-\(UUID().uuidString)", isDirectory: true)
        try fm.createDirectory(at: job, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])

        var devices: [String] = []
        var images: [URL] = []
        var preAttachDevices: Set<String> = []
        defer {
            detachMountedImages(job: job, devices: &devices, images: images, preAttachDevices: preAttachDevices)
        }

        let sourcePath = dmgURL.resolvingSymlinksInPath().standardizedFileURL.path
        if let existing = currentAttachedDevices(forImagePath: sourcePath) {
            preAttachDevices = existing
        }

        try checkCancellation()
        onStage?(.mounting)
        let mountRoot = job.appendingPathComponent("mount", isDirectory: true)
        try fm.createDirectory(at: mountRoot, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        let mountPoint = try attach(dmgURL, root: mountRoot, job: job, devices: &devices, images: &images)

        try checkCancellation()
        onStage?(.extracting)
        let candidates = try findAppBundles(in: mountPoint)
        guard !candidates.isEmpty else { throw AppUpdateStagerError.appNotFound }
        guard candidates.count == 1 else { throw AppUpdateStagerError.ambiguousAppBundle }
        let mountedApp = candidates[0]

        try validateBundleTree(at: mountedApp)

        try checkCancellation()
        onStage?(.staging)
        let targetParent = target.deletingLastPathComponent()
        let staged = targetParent.appendingPathComponent("\(Self.stagedPrefix)\(UUID().uuidString).app", isDirectory: true)
        var keepStaged = false
        defer {
            if !keepStaged {
                try? fm.removeItem(at: staged)
            }
        }
        do {
            try fm.copyItem(at: mountedApp, to: staged)
        } catch {
            throw AppUpdateStagerError.copyFailed(error.localizedDescription)
        }

        try checkCancellation()
        onStage?(.verifying)
        try validateBundleTree(at: staged)
        try validateInfoPlist(at: staged, expectedVersion: expectedVersion, currentOS: currentOS)
        if validateRuntimeLayout {
            try validateRequiredRuntimeFiles(at: staged)
        }
        if validateCodeSignature {
            try verifyCodeSignatureAndEntitlements(at: staged)
        }
        clearQuarantineIfPresent(at: staged)

        keepStaged = true
        return StagedAppUpdate(
            manifest: expectedManifest,
            version: expectedVersion,
            targetBundleURL: target,
            stagedBundleURL: staged,
            dmgURL: dmgURL
        )
    }

    private func checkCancellation() throws {
        if Task.isCancelled { throw AppUpdateStagerError.cancelled }
    }

    private func currentAttachedDevices(forImagePath imagePath: String) -> Set<String>? {
        let tool = URL(fileURLWithPath: "/usr/bin/hdiutil")
        guard let result = try? processRunner(tool, ["info", "-plist"], nil),
              result.exitCode == 0,
              let plist = try? PropertyListSerialization.propertyList(from: result.stdout, format: nil) as? [String: Any],
              let entries = plist["images"] as? [[String: Any]] else {
            return nil
        }
        var found: Set<String> = []
        for entry in entries {
            guard let path = entry["image-path"] as? String else { continue }
            let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
            guard resolved == imagePath else { continue }
            for entity in entry["system-entities"] as? [[String: Any]] ?? [] {
                if let dev = entity["dev-entry"] as? String { found.insert(dev) }
            }
        }
        return found
    }

    private func attach(_ image: URL, root: URL, job: URL, devices: inout [String], images: inout [URL]) throws -> URL {
        let tool = URL(fileURLWithPath: "/usr/bin/hdiutil")
        images.append(image)
        let result = try processRunner(
            tool,
            ["attach", "-plist", "-nobrowse", "-readonly", "-noidme", "-mountrandom", root.path, image.path],
            Data("qn\n".utf8)
        )
        guard result.exitCode == 0 else {
            throw AppUpdateStagerError.mountFailed(String(decoding: result.stderr, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines))
        }
        guard let plist = try? PropertyListSerialization.propertyList(from: result.stdout, format: nil) as? [String: Any],
              let entities = plist["system-entities"] as? [[String: Any]] else {
            throw AppUpdateStagerError.mountFailed("Invalid hdiutil attach output.")
        }
        for entity in entities {
            if let dev = entity["dev-entry"] as? String, !devices.contains(dev) {
                devices.append(dev)
            }
        }
        let base = root.resolvingSymlinksInPath().standardizedFileURL.path
        for entity in entities {
            if let path = entity["mount-point"] as? String {
                let mount = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL
                guard mount.path.hasPrefix(base + "/") else {
                    throw AppUpdateStagerError.mountFailed("Mount path escaped private directory.")
                }
                return mount
            }
        }
        throw AppUpdateStagerError.mountFailed("No mounted volume in disk image.")
    }

    private func detachMountedImages(job: URL, devices: inout [String], images: [URL], preAttachDevices: Set<String>) {
        let tool = URL(fileURLWithPath: "/usr/bin/hdiutil")
        func reportedMounts() -> [(String, String)]? {
            guard let result = try? processRunner(tool, ["info", "-plist"], nil),
                  result.exitCode == 0,
                  let plist = try? PropertyListSerialization.propertyList(from: result.stdout, format: nil) as? [String: Any],
                  let entries = plist["images"] as? [[String: Any]] else {
                return nil
            }
            let base = job.resolvingSymlinksInPath().standardizedFileURL.path
            let imagePaths = Set(images.map { $0.resolvingSymlinksInPath().standardizedFileURL.path })
            var found: [(String, String)] = []
            for entry in entries {
                let imagePath = (entry["image-path"] as? String)
                    .map { URL(fileURLWithPath: $0).resolvingSymlinksInPath().standardizedFileURL.path }
                let entities = entry["system-entities"] as? [[String: Any]] ?? []
                let privateMounts = entities.compactMap { entity -> String? in
                    guard let mount = entity["mount-point"] as? String else { return nil }
                    let resolved = URL(fileURLWithPath: mount).resolvingSymlinksInPath().standardizedFileURL.path
                    return resolved.hasPrefix(base + "/mount") ? resolved : nil
                }
                let ownedImage = imagePath.map { imagePaths.contains($0) } == true
                if ownedImage && !privateMounts.isEmpty {
                    for entity in entities {
                        if let dev = entity["dev-entry"] as? String, !preAttachDevices.contains(dev) {
                            found.append((dev, privateMounts.first ?? ""))
                        }
                    }
                } else {
                    for path in privateMounts { found.append(("", path)) }
                }
            }
            return found
        }

        if let mounts = reportedMounts() {
            for (dev, _) in mounts where !dev.isEmpty && !devices.contains(dev) {
                devices.append(dev)
            }
        }
        for device in devices.reversed() {
            let res = try? processRunner(tool, ["detach", device], nil)
            if res?.exitCode != 0 {
                _ = try? processRunner(tool, ["detach", "-force", device], nil)
            }
        }
        if let remaining = reportedMounts(), remaining.isEmpty {
            try? FileManager.default.removeItem(at: job)
        }
    }

    private func findAppBundles(in mountRoot: URL) throws -> [URL] {
        var rootStat = stat()
        guard lstat(mountRoot.path, &rootStat) == 0 else {
            throw AppUpdateStagerError.mountFailed("Cannot inspect mounted volume.")
        }
        let items = try FileManager.default.contentsOfDirectory(at: mountRoot, includingPropertiesForKeys: nil)
        var found: [URL] = []
        for item in items {
            var info = stat()
            guard lstat(item.path, &info) == 0, info.st_dev == rootStat.st_dev else { continue }
            guard (info.st_mode & S_IFMT) == S_IFDIR else { continue }
            if item.lastPathComponent == "Brinewell.app" {
                found.append(item)
            }
        }
        return found
    }

    func validateBundleTree(at bundleURL: URL) throws {
        var rootStat = stat()
        guard lstat(bundleURL.path, &rootStat) == 0, (rootStat.st_mode & S_IFMT) == S_IFDIR else {
            throw AppUpdateStagerError.invalidBundle("Bundle root must be a directory.")
        }
        let canonicalRoot = bundleURL.resolvingSymlinksInPath().standardizedFileURL.path
        var totalBytes: Int64 = 0

        func walk(_ url: URL) throws {
            var info = stat()
            guard lstat(url.path, &info) == 0 else {
                throw AppUpdateStagerError.invalidBundle("Cannot inspect \(url.lastPathComponent).")
            }
            guard info.st_dev == rootStat.st_dev else {
                throw AppUpdateStagerError.invalidBundle("Bundle crosses device boundary.")
            }
            switch info.st_mode & S_IFMT {
            case S_IFDIR:
                let entries = try FileManager.default.contentsOfDirectory(at: url, includingPropertiesForKeys: nil)
                for entry in entries {
                    try walk(entry)
                }
            case S_IFREG:
                guard info.st_size >= 0, info.st_size <= Self.maximumBundleBytes else {
                    throw AppUpdateStagerError.bundleTooLarge(info.st_size)
                }
                let (sum, overflow) = totalBytes.addingReportingOverflow(info.st_size)
                guard !overflow, sum <= Self.maximumBundleBytes else {
                    throw AppUpdateStagerError.bundleTooLarge(overflow ? Int64.max : sum)
                }
                totalBytes = sum
            case S_IFLNK:
                let target = try FileManager.default.destinationOfSymbolicLink(atPath: url.path)
                guard !target.hasPrefix("/") else {
                    throw AppUpdateStagerError.invalidBundle("Absolute symlink inside bundle: \(url.lastPathComponent)")
                }
                let resolved = url.resolvingSymlinksInPath().standardizedFileURL.path
                guard resolved == canonicalRoot || resolved.hasPrefix(canonicalRoot + "/") else {
                    throw AppUpdateStagerError.invalidBundle("Symlink escapes bundle: \(url.lastPathComponent)")
                }
            default:
                throw AppUpdateStagerError.invalidBundle("Unsupported special file inside bundle: \(url.lastPathComponent)")
            }
        }

        try walk(bundleURL)
    }

    private func validateInfoPlist(
        at bundleURL: URL,
        expectedVersion: AppVersion,
        currentOS: OSVersionRequirement
    ) throws {
        let plistURL = bundleURL.appendingPathComponent("Contents/Info.plist")
        guard let data = try? Data(contentsOf: plistURL),
              let plist = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any] else {
            throw AppUpdateStagerError.verificationFailed("Missing or unreadable Info.plist.")
        }
        guard (plist["CFBundleIdentifier"] as? String) == Self.expectedBundleIdentifier else {
            throw AppUpdateStagerError.verificationFailed("Unexpected bundle identifier.")
        }
        guard (plist["CFBundleExecutable"] as? String) == Self.expectedExecutableName else {
            throw AppUpdateStagerError.verificationFailed("Unexpected bundle executable.")
        }
        guard let short = plist["CFBundleShortVersionString"] as? String,
              let build = plist["CFBundleVersion"] as? String,
              let actualVersion = AppVersion.parse(shortVersion: short, build: build),
              actualVersion == expectedVersion else {
            throw AppUpdateStagerError.verificationFailed("App bundle version does not match signed manifest.")
        }
        if let minOSString = plist["LSMinimumSystemVersion"] as? String {
            guard let minOS = OSVersionRequirement.parse(minOSString), minOS.isSatisfied(by: currentOS) else {
                throw AppUpdateStagerError.verificationFailed("macOS \(minOSString) or later is required.")
            }
        }
    }

    private func validateRequiredRuntimeFiles(at bundleURL: URL) throws {
        let fm = FileManager.default
        let executablePaths: Set<String> = [
            "Contents/MacOS/Brinewell",
            "Contents/MacOS/brinewell-vm",
            "Contents/Helpers/virgl_render_server",
            "Contents/Helpers/brinewell-updater",
            "Contents/Resources/Runtime/gvproxy",
        ]
        for relative in Self.requiredRuntimeRelativePaths {
            let full = bundleURL.appendingPathComponent(relative)
            var info = stat()
            guard lstat(full.path, &info) == 0, (info.st_mode & S_IFMT) == S_IFREG else {
                throw AppUpdateStagerError.verificationFailed("Missing required component: \(relative)")
            }
            if executablePaths.contains(relative), !fm.isExecutableFile(atPath: full.path) {
                throw AppUpdateStagerError.verificationFailed("Component is not executable: \(relative)")
            }
        }
    }

    private func verifyCodeSignatureAndEntitlements(at bundleURL: URL) throws {
        let codesign = URL(fileURLWithPath: "/usr/bin/codesign")
        let verify = try processRunner(codesign, ["--verify", "--deep", "--strict", bundleURL.path], nil)
        guard verify.exitCode == 0 else {
            let stderr = String(decoding: verify.stderr, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            throw AppUpdateStagerError.verificationFailed(stderr.isEmpty ? "codesign verification failed" : stderr)
        }
        for binaryRelative in ["Contents/MacOS/Brinewell", "Contents/MacOS/brinewell-vm"] {
            let binaryURL = bundleURL.appendingPathComponent(binaryRelative)
            let ent = try processRunner(codesign, ["-d", "--entitlements", "-", "--xml", binaryURL.path], nil)
            guard ent.exitCode == 0,
                  let plist = try? PropertyListSerialization.propertyList(from: ent.stdout, format: nil) as? [String: Any],
                  (plist["com.apple.security.hypervisor"] as? Bool) == true else {
                throw AppUpdateStagerError.verificationFailed("Missing hypervisor entitlement on \(binaryRelative).")
            }
        }
    }

    private func clearQuarantineIfPresent(at bundleURL: URL) {
        let xattr = URL(fileURLWithPath: "/usr/bin/xattr")
        _ = try? processRunner(xattr, ["-dr", "com.apple.quarantine", bundleURL.path], nil)
    }
}
