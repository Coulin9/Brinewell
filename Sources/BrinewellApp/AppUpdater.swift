import AppKit
import BrinewellCore
import Darwin
import Foundation
import SwiftUI

@MainActor
final class AppUpdater: ObservableObject {
    enum Phase: Equatable {
        case idle
        case checking
        case upToDate(current: AppVersion, checkedAt: Date)
        case unsupportedOS(manifest: AppUpdateManifest, requiredOS: OSVersionRequirement)
        case available(manifest: AppUpdateManifest, installability: AppUpdateInstallability)
        case downloading(manifest: AppUpdateManifest, receivedBytes: Int64, totalBytes: Int64)
        case preparing(manifest: AppUpdateManifest, stage: AppUpdateStage)
        case readyToInstall(StagedAppUpdate)
        case manualInstallReady(manifest: AppUpdateManifest, dmgURL: URL, reason: AppUpdateInstallability)
        case waitingForVMShutdown(StagedAppUpdate)
        case installing(manifest: AppUpdateManifest)
        case failed(message: String, manifest: AppUpdateManifest?)
    }

    @Published private(set) var phase: Phase = .idle
    @Published var isPresentingSheet = false
    @Published private(set) var bannerManifest: AppUpdateManifest?
    @Published private(set) var postUpdateError: String?
    @Published private(set) var postUpdateSucceededVersion: String?
    @Published private(set) var installBlockedMessage: String?
    @Published var automaticallyChecksForUpdates: Bool {
        didSet {
            preferences.automaticallyChecksForUpdates = automaticallyChecksForUpdates
        }
    }
    @Published private(set) var lastCheckDate: Date?

    let currentVersion: AppVersion
    private(set) var armedStagedUpdate: StagedAppUpdate?

    var networkConfiguration: (() -> VMNetworkConfiguration)?
    var isVMBusy: (() -> Bool)?
    var blockingTaskMessage: (() -> String?)?
    var requestVMShutdown: (() -> Void)?
    var requestTerminationForUpdate: (() -> Void)?

    private let preferences: AppUpdatePreferences
    private let client: AppUpdateClient
    private let bundleURL: URL
    private var activeTask: Task<Void, Never>?
    private var launchCheckScheduled = false

    init(
        preferences: AppUpdatePreferences = AppUpdatePreferences(),
        client: AppUpdateClient = AppUpdateClient(),
        bundleURL: URL = Bundle.main.bundleURL,
        currentVersion: AppVersion? = AppVersion.current()
    ) {
        self.preferences = preferences
        self.client = client
        self.bundleURL = bundleURL
        self.currentVersion = currentVersion ?? AppVersion(major: 0, minor: 0, patch: 0)
        self.automaticallyChecksForUpdates = preferences.automaticallyChecksForUpdates
        self.lastCheckDate = preferences.lastCheckDate
    }

    var isBusy: Bool {
        switch phase {
        case .checking, .downloading, .preparing, .waitingForVMShutdown, .installing:
            return true
        default:
            return false
        }
    }

    var isInstalling: Bool {
        switch phase {
        case .waitingForVMShutdown, .installing:
            return true
        default:
            return false
        }
    }

    var readyStagedUpdate: StagedAppUpdate? {
        if case .readyToInstall(let staged) = phase { return staged }
        return nil
    }

    var activeManifest: AppUpdateManifest? {
        switch phase {
        case .unsupportedOS(let m, _),
             .available(let m, _),
             .downloading(let m, _, _),
             .preparing(let m, _),
             .manualInstallReady(let m, _, _),
             .installing(let m):
            return m
        case .readyToInstall(let staged), .waitingForVMShutdown(let staged):
            return staged.manifest
        case .failed(_, let m):
            return m
        case .idle, .checking, .upToDate:
            return nil
        }
    }

    func onLaunch() {
        guard !launchCheckScheduled else { return }
        launchCheckScheduled = true

        if let result = AppUpdateInstallResult.consume() {
            switch result.status {
            case .succeeded:
                postUpdateSucceededVersion = result.targetVersion
                cleanupCachedDMGs(keepingName: nil)
            case .failed:
                let detail = result.message ?? String(localized: "Unknown error")
                postUpdateError = String(localized: "The previous update to Brinewell \(result.targetVersion) could not be completed: \(detail)")
            }
        }

        let targetURL = bundleURL
        Task.detached(priority: .utility) {
            AppUpdateStager.cleanupStaleStagedBundles(nextTo: targetURL)
        }

        guard !AppUpdateStager.shouldSuppressAutomaticCheck(bundleURL: bundleURL),
              preferences.shouldPerformAutomaticCheck() else {
            return
        }

        Task { @MainActor [weak self] in
            try? await Task.sleep(for: .seconds(5))
            guard let self, !Task.isCancelled, self.phase == .idle else { return }
            self.checkForUpdates(userInitiated: false)
        }
    }

    func openUpdateSheet() {
        isPresentingSheet = true
    }

    func dismissBanner() {
        bannerManifest = nil
    }

    func dismissPostUpdateNotice() {
        postUpdateError = nil
        postUpdateSucceededVersion = nil
    }

    func checkForUpdates(userInitiated: Bool) {
        if userInitiated {
            isPresentingSheet = true
        }
        switch phase {
        case .checking, .downloading, .preparing, .waitingForVMShutdown, .installing:
            return
        case .readyToInstall, .manualInstallReady:
            if userInitiated { return }
            return
        default:
            break
        }

        installBlockedMessage = nil
        phase = .checking
        let current = currentVersion
        let network = networkConfiguration?()
        let client = self.client
        let bundleURL = self.bundleURL

        activeTask?.cancel()
        activeTask = Task { @MainActor [weak self] in
            guard let self else { return }
            defer { self.activeTask = nil }
            do {
                let (feedURL, customOrigin) = try AppUpdateClient.resolveFeedURL()
                let outcome = try await client.checkForUpdates(
                    currentVersion: current,
                    feedURL: feedURL,
                    customFeedOrigin: customOrigin,
                    network: network
                )
                try Task.checkCancellation()
                let now = Date()
                self.preferences.lastCheckDate = now
                self.lastCheckDate = now

                switch outcome {
                case .upToDate(let current, _):
                    self.bannerManifest = nil
                    self.phase = userInitiated ? .upToDate(current: current, checkedAt: now) : .idle

                case .unsupportedOS(_, let manifest, let requiredOS):
                    self.bannerManifest = nil
                    if userInitiated {
                        self.phase = .unsupportedOS(manifest: manifest, requiredOS: requiredOS)
                    } else {
                        self.phase = .idle
                    }

                case .updateAvailable(_, let manifest):
                    self.cleanupCachedDMGs(keepingName: manifest.asset.name)
                    if !userInitiated,
                       let version = manifest.appVersion,
                       self.preferences.isSkipped(version) {
                        self.bannerManifest = nil
                        self.phase = .idle
                        return
                    }
                    let installability = AppUpdateStager.evaluateInstallability(bundleURL: bundleURL)
                    self.phase = .available(manifest: manifest, installability: installability)
                    self.bannerManifest = manifest
                }
            } catch is CancellationError {
                if case .checking = self.phase {
                    self.phase = .idle
                }
            } catch {
                if userInitiated {
                    self.phase = .failed(message: error.localizedDescription, manifest: nil)
                } else {
                    self.phase = .idle
                }
            }
        }
    }

    func downloadAndPrepare(manifest: AppUpdateManifest, autoInstallIfIdle: Bool = true) {
        guard !isBusy else { return }
        installBlockedMessage = nil
        isPresentingSheet = true

        let network = networkConfiguration?()
        let client = self.client
        let targetBundleURL = self.bundleURL
        let destinationURL = AppUpdateInstallResult.defaultCacheDirectory
            .appendingPathComponent(manifest.asset.name)

        phase = .downloading(manifest: manifest, receivedBytes: 0, totalBytes: manifest.asset.size)

        activeTask?.cancel()
        activeTask = Task { @MainActor [weak self] in
            guard let self else { return }
            defer { self.activeTask = nil }
            do {
                let (_, customOrigin) = try AppUpdateClient.resolveFeedURL()
                let downloadedURL = try await client.downloadAsset(
                    for: manifest,
                    to: destinationURL,
                    customFeedOrigin: customOrigin,
                    network: network
                ) { [weak self] received, total in
                    Task { @MainActor [weak self] in
                        guard let self, case .downloading(let active, _, _) = self.phase,
                              active == manifest else { return }
                        self.phase = .downloading(
                            manifest: manifest,
                            receivedBytes: received,
                            totalBytes: total
                        )
                    }
                }
                try Task.checkCancellation()

                let installability = AppUpdateStager.evaluateInstallability(bundleURL: targetBundleURL)
                guard installability.canInstallInPlace else {
                    self.phase = .manualInstallReady(
                        manifest: manifest,
                        dmgURL: downloadedURL,
                        reason: installability
                    )
                    return
                }

                self.phase = .preparing(manifest: manifest, stage: .mounting)
                let staged = try await Task.detached(priority: .userInitiated) {
                    try await AppUpdateStager().stageUpdate(
                        from: downloadedURL,
                        expectedManifest: manifest,
                        targetBundleURL: targetBundleURL
                    ) { [weak self] stage in
                        Task { @MainActor [weak self] in
                            guard let self, case .preparing(let active, _) = self.phase,
                                  active == manifest else { return }
                            self.phase = .preparing(manifest: manifest, stage: stage)
                        }
                    }
                }.value

                try Task.checkCancellation()
                self.phase = .readyToInstall(staged)
                self.bannerManifest = manifest

                if autoInstallIfIdle && self.isVMBusy?() != true && self.blockingTaskMessage?() == nil {
                    self.installStagedUpdate(staged, shutdownVMIfNeeded: false)
                }
            } catch is CancellationError {
                let installability = AppUpdateStager.evaluateInstallability(bundleURL: targetBundleURL)
                self.phase = .available(manifest: manifest, installability: installability)
            } catch {
                self.phase = .failed(message: error.localizedDescription, manifest: manifest)
            }
        }
    }

    func installStagedUpdate(_ staged: StagedAppUpdate, shutdownVMIfNeeded: Bool) {
        if let reason = blockingTaskMessage?() {
            installBlockedMessage = reason
            isPresentingSheet = true
            return
        }
        installBlockedMessage = nil

        if isVMBusy?() == true {
            guard shutdownVMIfNeeded else {
                isPresentingSheet = true
                return
            }
            armedStagedUpdate = staged
            phase = .waitingForVMShutdown(staged)
            requestVMShutdown?()
            return
        }

        armedStagedUpdate = staged
        phase = .installing(manifest: staged.manifest)
        requestTerminationForUpdate?()
    }

    /// Invoked by `AppDelegate` once the VM is stopped and any pending disk resize has settled.
    /// Copies `brinewell-updater` to a private temporary directory and launches it detached.
    /// Returns `true` when the helper is running and the app should proceed to terminate.
    func spawnHelperForArmedUpdate() -> Bool {
        guard let staged = armedStagedUpdate else { return true }
        let helperSource = bundleURL.appendingPathComponent("Contents/Helpers/brinewell-updater")
        let fm = FileManager.default
        guard fm.isExecutableFile(atPath: helperSource.path) else {
            armedStagedUpdate = nil
            phase = .failed(
                message: String(localized: "The bundled update helper is missing. Reinstall Brinewell to restore self-update."),
                manifest: staged.manifest
            )
            isPresentingSheet = true
            return false
        }

        let cacheDir = AppUpdateInstallResult.defaultCacheDirectory
        let runnerDir = cacheDir.appendingPathComponent("runner-\(UUID().uuidString)", isDirectory: true)
        let helperCopy = runnerDir.appendingPathComponent("brinewell-updater")
        let logURL = AppUpdateInstallResult.defaultHelperLogURL

        do {
            try fm.createDirectory(at: runnerDir, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
            try fm.copyItem(at: helperSource, to: helperCopy)
            try fm.setAttributes([.posixPermissions: 0o700], ofItemAtPath: helperCopy.path)

            if !fm.fileExists(atPath: logURL.path) {
                fm.createFile(atPath: logURL.path, contents: nil, attributes: [.posixPermissions: 0o600])
            }
            let logHandle = try FileHandle(forWritingTo: logURL)
            try logHandle.truncate(atOffset: 0)

            let process = Process()
            process.executableURL = helperCopy
            process.arguments = [
                "--parent-pid", String(getpid()),
                "--target", staged.targetBundleURL.path,
                "--staged", staged.stagedBundleURL.path,
                "--expected-version", staged.version.shortVersionString,
                "--expected-build", String(staged.version.build),
                "--result-file", AppUpdateInstallResult.defaultResultFileURL.path,
                "--cleanup-dmg", staged.dmgURL.path,
                "--cleanup-self-dir", runnerDir.path,
                "--relaunch",
            ]
            process.standardInput = FileHandle.nullDevice
            process.standardOutput = logHandle
            process.standardError = logHandle
            try process.run()
            try? logHandle.close()

            armedStagedUpdate = nil
            phase = .installing(manifest: staged.manifest)
            return true
        } catch {
            try? fm.removeItem(at: runnerDir)
            armedStagedUpdate = nil
            phase = .failed(
                message: String(localized: "Could not start the update installer: \(error.localizedDescription)"),
                manifest: staged.manifest
            )
            isPresentingSheet = true
            return false
        }
    }

    func cancelActiveOperation() {
        let currentManifest = activeManifest
        activeTask?.cancel()
        activeTask = nil
        if case .waitingForVMShutdown = phase {
            return
        }
        armedStagedUpdate = nil
        installBlockedMessage = nil
        if let manifest = currentManifest {
            let installability = AppUpdateStager.evaluateInstallability(bundleURL: bundleURL)
            phase = .available(manifest: manifest, installability: installability)
        } else {
            phase = .idle
        }
    }

    func cancelAndCleanForManualQuit() async {
        activeTask?.cancel()
        await activeTask?.value
        activeTask = nil
        if armedStagedUpdate == nil, case .readyToInstall(let staged) = phase {
            try? FileManager.default.removeItem(at: staged.stagedBundleURL)
        }
    }

    func skipVersion(_ manifest: AppUpdateManifest) {
        if let version = manifest.appVersion {
            preferences.skip(version)
        }
        if case .readyToInstall(let staged) = phase {
            try? FileManager.default.removeItem(at: staged.stagedBundleURL)
        }
        bannerManifest = nil
        isPresentingSheet = false
        phase = .idle
    }

    func revealDownloadedDMG(_ url: URL) {
        NSWorkspace.shared.activateFileViewerSelecting([url])
    }

    func openDownloadedDMG(_ url: URL) {
        NSWorkspace.shared.open(url)
    }

    private func cleanupCachedDMGs(keepingName: String?) {
        let cacheDir = AppUpdateInstallResult.defaultCacheDirectory
        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: cacheDir, includingPropertiesForKeys: nil, options: []
        ) else { return }
        for entry in entries {
            let name = entry.lastPathComponent
            if name.hasSuffix(".dmg") && name != keepingName {
                try? FileManager.default.removeItem(at: entry)
                try? FileManager.default.removeItem(at: entry.appendingPathExtension("meta.json"))
            }
        }
    }
}
