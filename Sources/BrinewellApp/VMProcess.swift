import AppKit
import BrinewellCore
import BrinewellVMRuntime
import Darwin
import Foundation

@MainActor
final class VMProcess: ObservableObject {
    enum State {
        case idle, starting, running, stopping, restarting, failed

        var title: String {
            switch self {
            case .idle: String(localized: "Idle")
            case .starting: String(localized: "Starting")
            case .running: String(localized: "Running")
            case .stopping: String(localized: "Stopping")
            case .restarting: String(localized: "Restarting…")
            case .failed: String(localized: "Failed")
            }
        }
    }
    enum InstalledGamesSource: Equatable {
        case none, cache, diskImage, liveVM
    }

    @Published private(set) var state: State = .idle
    @Published private(set) var error: String?
    @Published private(set) var workContextWarning: String?
    @Published private(set) var uu = UUPluginStatus()
    @Published private(set) var graphicsApplied: GraphicsBackend?
    @Published private(set) var graphicsError: String?
    @Published private(set) var availableGraphicsBackends: Set<GraphicsBackend> = []
    @Published private(set) var graphicsOverridesError: String?
    @Published private(set) var installedGames: [InstalledSteamGame] = []
    @Published private(set) var installedGamesSyncedAt: Date?
    @Published private(set) var installedGamesKnownNames: [UInt32: String] = [:]
    @Published private(set) var installedGamesSource: InstalledGamesSource = .none
    @Published private(set) var installedGamesScanError: String?
    @Published private(set) var offlineDiskNeedsRecovery = false
    @Published private(set) var offlineInaccessibleLibraries: [String] = []
    @Published private(set) var isRefreshingInstalledGames = false
    @Published private(set) var runDirectory: URL?
    @Published private(set) var hostDisplayID: UInt32?
    @Published private(set) var adminSnapshot: VMAdminSnapshot?
    @Published private(set) var adminConnected = false
    @Published private(set) var adminLastSyncedAt: Date?
    @Published private(set) var sshForwardState: VMSSHForwardState = .unpublished
    @Published private(set) var sshPort = VMSSHEndpoint.defaultPort
    @Published private(set) var isUpdatingSSH = false
    @Published private(set) var isUpdatingPassword = false
    @Published private(set) var adminActionError: String?
    private var adminSnapshotDiskID: String?
    private var runningDiskID: String?
    private var runningDiskPath: String?
    private var configuredDiskPath: String?
    private var installedGamesDiskKey: String?
    private let installedGamesStore: InstalledGamesStore? = {
        guard let url = try? InstalledGamesStore.defaultURL() else { return nil }
        return InstalledGamesStore(url: url)
    }()
    var busy: Bool { state == .starting || state == .running || state == .stopping || state == .restarting }
    var logPath: String? { runDirectory?.appendingPathComponent("host.log").path }
    private var runtime: Runtime?
    private var graphicsRequested: GraphicsBackend?
    private var graphicsTimeout: Task<Void, Never>?
    private var currentGameGraphicsBackends: [UInt32: GraphicsBackend] = [:]
    private var graphicsOverridesRequested: [UInt32: GraphicsBackend]?
    private var graphicsOverridesTimeout: Task<Void, Never>?
    private var installedGamesRefreshTimeout: Task<Void, Never>?
    private var offlineGamesScanTask: Task<Void, Never>?
    private var offlineGamesScanGeneration: UInt64 = 0
    private var runtimeLog: RuntimeLog?
    private var session = VMSessionPolicy()
    private var sessionDiskFD: Int32 = -1
    private var launchArguments: [String] = []
    private var preservedWindow: VMWindow?
    var onExit: (() -> Void)?
    var onSettled: (() -> Void)?
    var onTerminationWillSettle: (() -> Void)?
    var onTerminateWhenSettled: (() -> Void)?
    var onShrinkReset: (() -> Void)?
    var preservedOverrideAppIDs: (() -> Set<UInt32>)?

    func start(configuration: VMConfiguration, host: HostCapabilities, display: HostDisplayCapabilities?,
               shrinkHomeKiB: UInt64? = nil, willLaunch: (() -> Void)? = nil) {
        guard !busy, runtime == nil else { return }
        cancelOfflineGamesScan()
        syncAdminDiskContext(diskPath: configuration.diskImagePath)
        syncInstalledGamesDiskContext(diskPath: configuration.diskImagePath)
        session.begin(shrinkPreparation: shrinkHomeKiB != nil)
        workContextWarning = nil
        uu = UUPluginStatus()
        resetGraphics()
        do {
            try configuration.validate(for: host)
            guard let display, let currentDisplay = HostDisplayCapabilities.detect(displayID: display.id) else {
                throw Failure(String(localized: "Could not read the available display modes for the host display."))
            }
            try currentDisplay.validate(configuration.display)
            guard let disk = configuration.diskImagePath, FileManager.default.isWritableFile(atPath: disk) else {
                throw Failure(String(localized: "Choose an existing writable disk image."))
            }
            runningDiskID = diskIdentity(forPath: disk)
            runningDiskPath = disk
            let contents = Bundle.main.bundleURL.appendingPathComponent("Contents")
            let resources = contents.appendingPathComponent("Resources/Runtime")
            for name in ["Image", "initramfs.cpio.gz", "brinewell-layer.img", "gvproxy"] {
                let path = resources.appendingPathComponent(name).path
                guard FileManager.default.isReadableFile(atPath: path), name != "gvproxy" || FileManager.default.isExecutableFile(atPath: path) else {
                    throw Failure(String(localized: "Runtime resource unavailable: \(path)"))
                }
            }
            let renderer = contents.appendingPathComponent("Helpers/virgl_render_server")
            let driver = contents.appendingPathComponent("Frameworks/libvulkan_kosmickrisp.dylib")
            guard FileManager.default.isExecutableFile(atPath: renderer.path),
                  (try? renderer.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true else {
                throw Failure(String(localized: "Runtime renderer unavailable: \(renderer.path)"))
            }
            guard FileManager.default.isReadableFile(atPath: driver.path),
                  (try? driver.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true else {
                throw Failure(String(localized: "Runtime Vulkan driver unavailable: \(driver.path)"))
            }
            let directory = URL(fileURLWithPath: "/tmp/brinewell-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
            runDirectory = directory
            let networkConfig = directory.appendingPathComponent("network.json")
            try configuration.network.write(to: networkConfig)
            let gameBackendsConfig = directory.appendingPathComponent("game-graphics-backends.json")
            try GameGraphicsBackendCodec.write(configuration.gameGraphicsBackends, to: gameBackendsConfig)
            currentGameGraphicsBackends = configuration.gameGraphicsBackends
            let log = directory.appendingPathComponent("host.log")
            runtimeLog = try RuntimeLog(url: log)

            // Build the same CLI argument vector the standalone VM used, so
            // RuntimeOptions (disk FD, neptune probe, etc.) behaves identically.
            var arguments = [
                "--resources", resources.path, "--disk", disk,
                "--cpus", "\(configuration.cpuCount)", "--memory-gib", "\(configuration.memoryGiB)",
                "--display-width", "\(configuration.display.width)",
                "--display-height", "\(configuration.display.height)",
                "--display-refresh-rate", "\(configuration.display.refreshRate)",
                "--host-display-id", "\(currentDisplay.id)",
                "--run-directory", directory.path,
                "--network-config", networkConfig.path,
                "--graphics-backend", configuration.graphicsBackend.rawValue,
                "--game-graphics-backends", gameBackendsConfig.path,
                "--neptune-aperture-mib", "\(configuration.neptuneApertureMiB)",
                "--neptune-multi-ring", configuration.neptuneMultiRing ? "1" : "0",
                "--game-hud-level", String(configuration.gameHUDLevel.rawValue),
                "--game-hud-position", configuration.gameHUDPosition.rawValue,
            ]
            if let gpuMemoryBudgetMiB = configuration.gpuMemoryBudgetMiB {
                arguments += ["--gpu-memory-budget-mib", "\(gpuMemoryBudgetMiB)"]
            }
            if let shrinkHomeKiB {
                arguments += ["--shrink-home-kib", "\(shrinkHomeKiB)"]
            }
            if let framework = configuration.d3dMetalFrameworkPath {
                arguments += ["--d3dmetal-framework", framework]
            }
            if let folder = configuration.sharedFolder {
                arguments += ["--shared-folder", folder.path, "--shared-folder-read-only", folder.readOnly ? "1" : "0"]
            }
            let options = try RuntimeOptions(arguments: arguments)
            do { sessionDiskFD = try options.dupDiskFD() }
            catch { close(options.diskFD); throw error }
            launchArguments = arguments
            if let index = launchArguments.firstIndex(of: "--shrink-home-kib") {
                launchArguments.removeSubrange(index...index + 1)
            }
            try launch(options: options, existingWindow: nil, willLaunch: willLaunch)
        } catch {
            startFailed(error)
        }
    }

    private func diskIdentity(forPath path: String) -> String? {
        guard !path.isEmpty else { return nil }
        if let attributes = try? FileManager.default.attributesOfItem(atPath: path),
           let dev = attributes[.systemNumber], let ino = attributes[.systemFileNumber] {
            return "\(dev):\(ino)"
        }
        return URL(fileURLWithPath: path).standardizedFileURL.path
    }

    public func syncAdminDiskContext(diskPath: String?) {
        configuredDiskPath = diskPath
        guard !session.active else { return }
        let identity = diskPath.flatMap { diskIdentity(forPath: $0) }
        if identity != adminSnapshotDiskID {
            adminSnapshot = nil
            adminLastSyncedAt = nil
            adminActionError = nil
            adminSnapshotDiskID = nil
        }
    }

    private func cancelOfflineGamesScan() {
        offlineGamesScanGeneration &+= 1
        offlineGamesScanTask?.cancel()
        offlineGamesScanTask = nil
        if state != .running {
            isRefreshingInstalledGames = false
        }
        offlineDiskNeedsRecovery = false
        offlineInaccessibleLibraries = []
        installedGamesScanError = nil
    }

    public func syncInstalledGamesDiskContext(diskPath: String?) {
        configuredDiskPath = diskPath
        guard !session.active else { return }
        let key = diskPath.flatMap { $0.isEmpty ? nil : InstalledGamesStore.diskKey(forPath: $0) }
        guard key != installedGamesDiskKey else { return }
        cancelOfflineGamesScan()
        installedGamesDiskKey = key
        if let diskPath, !diskPath.isEmpty, let snapshot = installedGamesStore?.load(forDiskPath: diskPath) {
            applyInstalledGamesSnapshot(snapshot)
            installedGamesSource = .cache
        } else {
            installedGames = []
            installedGamesSyncedAt = nil
            installedGamesKnownNames = [:]
            installedGamesSource = .none
        }
    }

    private func applyInstalledGamesSnapshot(_ snapshot: InstalledGamesSnapshot) {
        installedGames = snapshot.games
        installedGamesSyncedAt = snapshot.syncedAt
        var names: [UInt32: String] = [:]
        for (rawKey, name) in snapshot.knownNames {
            if let id = UInt32(rawKey), id > 0 { names[id] = name }
        }
        for game in snapshot.games {
            names[game.appID] = game.name
        }
        installedGamesKnownNames = names
    }

    private func recordInstalledGames(_ games: [InstalledSteamGame], diskPath: String?, source: InstalledGamesSource) {
        installedGamesRefreshTimeout?.cancel()
        installedGamesRefreshTimeout = nil
        isRefreshingInstalledGames = false
        installedGamesSource = source
        if source == .liveVM {
            offlineDiskNeedsRecovery = false
            offlineInaccessibleLibraries = []
            installedGamesScanError = nil
        }
        let now = Date()
        if let diskPath, !diskPath.isEmpty,
           let saved = try? installedGamesStore?.save(
               games: games,
               syncedAt: now,
               forDiskPath: diskPath,
               preservingOverrides: preservedOverrideAppIDs?() ?? []
           ) {
            installedGamesDiskKey = InstalledGamesStore.diskKey(forPath: diskPath)
            applyInstalledGamesSnapshot(saved)
        } else {
            installedGames = games
            installedGamesSyncedAt = now
            var names = installedGamesKnownNames
            for game in games { names[game.appID] = game.name }
            installedGamesKnownNames = names
        }
    }

    func refreshInstalledGames(diskPath: String?, sharedFolder: VMSharedFolder?) {
        if state == .running {
            guard let runtime, !isRefreshingInstalledGames else { return }
            isRefreshingInstalledGames = true
            installedGamesScanError = nil
            installedGamesRefreshTimeout?.cancel()
            installedGamesRefreshTimeout = Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: 5_000_000_000)
                guard let self, !Task.isCancelled else { return }
                self.isRefreshingInstalledGames = false
            }
            runtime.requestInstalledGames()
            return
        }
        guard !busy, !isRefreshingInstalledGames else { return }
        guard let diskPath, !diskPath.isEmpty else {
            cancelOfflineGamesScan()
            installedGames = []
            installedGamesSyncedAt = nil
            installedGamesKnownNames = [:]
            installedGamesSource = .none
            return
        }
        offlineGamesScanTask?.cancel()
        offlineGamesScanGeneration &+= 1
        let generation = offlineGamesScanGeneration
        isRefreshingInstalledGames = true
        installedGamesScanError = nil
        offlineGamesScanTask = Task { @MainActor [weak self] in
            let outcome: Result<OfflineGamesScanResult, Error> = await Task.detached(priority: .userInitiated) {
                Result { try OfflineSteamGameScanner.scan(diskImagePath: diskPath, sharedFolder: sharedFolder) }
            }.value
            guard let self, !Task.isCancelled, self.offlineGamesScanGeneration == generation, !self.busy else { return }
            self.offlineGamesScanTask = nil
            self.isRefreshingInstalledGames = false
            switch outcome {
            case .success(let result):
                self.offlineDiskNeedsRecovery = result.diskNeedsRecovery
                self.offlineInaccessibleLibraries = result.inaccessibleLibraries
                self.installedGamesScanError = nil
                self.recordInstalledGames(result.games, diskPath: diskPath, source: .diskImage)
            case .failure(let error):
                self.offlineDiskNeedsRecovery = false
                self.offlineInaccessibleLibraries = []
                self.installedGamesScanError = error.localizedDescription
            }
        }
    }

    func clearGraphicsOverridesError() { graphicsOverridesError = nil }

    private func recordAdminSnapshot(_ snapshot: VMAdminSnapshot, diskID: String?) {
        adminSnapshot = snapshot
        adminLastSyncedAt = Date()
        adminSnapshotDiskID = diskID
    }

    private func resetAdminConnection() {
        adminConnected = false
        sshForwardState = .unpublished
        isUpdatingSSH = false
        isUpdatingPassword = false
    }

    func requestAdminRefresh() { runtime?.requestAdminRefresh() }
    func clearAdminActionError() { adminActionError = nil }

    func setGuestSSH(enabled: Bool) {
        guard state == .running, adminConnected, !isUpdatingSSH, let runtime else { return }
        isUpdatingSSH = true
        adminActionError = nil
        let token = session.generation
        let diskID = runningDiskID
        runtime.setGuestSSH(enabled: enabled) { [weak self] result in
            Task { @MainActor in
                guard let self, self.session.accepts(token), !self.session.requestedStop else { return }
                self.isUpdatingSSH = false
                switch result {
                case .success(let snapshot): self.recordAdminSnapshot(snapshot, diskID: diskID)
                case .failure(let code): self.adminActionError = adminErrorMessage(code)
                }
            }
        }
    }

    func setGuestSudoPassword(_ password: String, confirmUnlock: Bool) async -> Result<Void, VMAdminErrorCode> {
        guard state == .running, adminConnected, let runtime else { return .failure(.notConnected) }
        guard !isUpdatingPassword else { return .failure(.busy) }
        isUpdatingPassword = true
        let token = session.generation
        let diskID = runningDiskID
        let result: Result<VMAdminSnapshot, VMAdminErrorCode> = await withCheckedContinuation { continuation in
            runtime.setGuestSudoPassword(password, confirmUnlock: confirmUnlock) { continuation.resume(returning: $0) }
        }
        guard session.accepts(token), !session.requestedStop else { return .failure(.disconnected) }
        isUpdatingPassword = false
        switch result {
        case .success(let snapshot):
            recordAdminSnapshot(snapshot, diskID: diskID)
            runtime.requestAdminRefresh()
            return .success(())
        case .failure(let code): return .failure(code)
        }
    }

    func setGameHUD(level: GameHUDLevel, position: GameHUDPosition) {
        runtime?.setGameHUD(level: level, position: position)
    }

    func installUU() {
        guard uu.canInstall, let runtime, !session.requestedStop else { return }
        do {
            try runtime.installUU()
            uu.beginInstallation()
        } catch { uu.fail((error as? LocalizedError)?.errorDescription ?? String(describing: error)) }
    }

    func refreshUUStatus() {
        guard uu.canRefresh, let runtime, !session.requestedStop else { return }
        do { try runtime.refreshUUStatus() }
        catch { uu.fail((error as? LocalizedError)?.errorDescription ?? String(describing: error)) }
    }

    /// Live backend switch applied on the next game launch. The runtime
    /// rejects a backend that failed startup validation.
    @discardableResult
    func setGraphicsBackend(_ backend: GraphicsBackend) -> Bool {
        guard state == .running, let runtime else { return false }
        do {
            try runtime.setGraphicsBackend(backend)
            updateRebootGraphicsBackend(backend)
            graphicsError = nil
            graphicsRequested = backend
            graphicsTimeout?.cancel()
            graphicsTimeout = Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: 5_000_000_000)
                guard let self, !Task.isCancelled, self.state == .running,
                      self.graphicsRequested == backend,
                      self.graphicsApplied != backend else { return }
                self.graphicsError = String(localized: "The guest did not confirm the graphics backend change.")
            }
            return true
        } catch {
            graphicsError = error.localizedDescription
            return false
        }
    }

    /// Live per-game backend overrides applied on the next game launch.
    @discardableResult
    func setGameGraphicsBackends(_ overrides: [UInt32: GraphicsBackend]) -> Bool {
        guard state == .running, let runtime else { return false }
        do {
            try runtime.setGameGraphicsBackends(overrides)
            currentGameGraphicsBackends = overrides
            if let directory = runDirectory {
                try? GameGraphicsBackendCodec.write(
                    overrides, to: directory.appendingPathComponent("game-graphics-backends.json")
                )
            }
            graphicsOverridesError = nil
            graphicsOverridesRequested = overrides
            graphicsOverridesTimeout?.cancel()
            graphicsOverridesTimeout = Task { @MainActor [weak self] in
                try? await Task.sleep(nanoseconds: 5_000_000_000)
                guard let self, !Task.isCancelled, self.state == .running,
                      self.graphicsOverridesRequested == overrides else { return }
                self.graphicsOverridesError = String(localized: "The guest did not confirm the per-game graphics backend change.")
            }
            return true
        } catch {
            graphicsOverridesError = error.localizedDescription
            return false
        }
    }

    private func updateRebootGraphicsBackend(_ backend: GraphicsBackend) {
        if let index = launchArguments.firstIndex(of: "--graphics-backend") {
            launchArguments[index + 1] = backend.rawValue
        }
    }

    private func launch(options: RuntimeOptions, existingWindow: VMWindow?, willLaunch: (() -> Void)? = nil) throws {
        let rt: Runtime
        do { rt = try Runtime(options: options, existingWindow: existingWindow) }
        catch { close(options.diskFD); throw error }
        let token = session.beginBoot()
        error = nil
        let diskID = runningDiskID
        let diskPath = runningDiskPath
        availableGraphicsBackends = rt.availableGraphicsBackends
        rt.onAdminUpdate = { [weak self] update in
            Task { @MainActor in
                guard let self, self.session.accepts(token), !self.session.requestedStop else { return }
                self.adminConnected = update.connected
                self.sshForwardState = update.forwardState
                self.sshPort = update.sshPort
                if let snapshot = update.snapshot, update.connected {
                    self.recordAdminSnapshot(snapshot, diskID: diskID)
                }
            }
        }
        reportHandler = { [weak self] line in
            Task { @MainActor in self?.receive(line, generation: token) }
        }
        rt.shouldPreserveWindowOnReset = { [weak self] in
            guard let self, self.session.accepts(token) else { return false }
            return self.session.shouldPreserveWindow
        }
        rt.onShutdownRequested = { [weak self] in
            guard let self, self.session.active, self.session.generation == token ||
                    (self.state == .restarting && self.session.generation == token + 1) ||
                    (self.state == .starting && self.session.generation == token + 2) else { return }
            self.stop()
        }
        rt.onOutcome = { [weak self, weak rt] outcome in
            guard let self, let rt, self.session.accepts(token) else { return }
            self.vmExited(outcome, runtime: rt, generation: token)
        }
        rt.onGraphicsApplied = { [weak self] mode in
            guard let self, self.session.accepts(token) else { return }
            self.graphicsApplied = mode
            self.updateRebootGraphicsBackend(mode)
            self.graphicsError = nil
            if mode == self.graphicsRequested {
                self.graphicsTimeout?.cancel()
                self.graphicsTimeout = nil
            }
        }
        rt.onGraphicsOverridesApplied = { [weak self] overrides in
            guard let self, self.session.accepts(token) else { return }
            self.graphicsOverridesError = nil
            if overrides == self.graphicsOverridesRequested {
                self.graphicsOverridesTimeout?.cancel()
                self.graphicsOverridesTimeout = nil
                self.graphicsOverridesRequested = nil
            }
        }
        rt.onInstalledGames = { [weak self] games in
            guard let self, self.session.accepts(token) else { return }
            self.recordInstalledGames(games, diskPath: diskPath, source: .liveVM)
        }
        runtime = rt
        preservedWindow = nil
        willLaunch?()
        state = .starting
        Task { @MainActor [self] in
            do { try await rt.start() }
            catch {
                guard session.generation == token, session.active else { return }
                if session.requestedStop || error is CancellationError { finish(clean: false, failure: nil) }
                else { startFailed(error) }
            }
        }
    }

    private func startFailed(_ failure: Error) {
        let message = (failure as? LocalizedError)?.errorDescription ?? String(describing: failure)
        report("BRINEWELL error \(message)")
        finish(clean: false, failure: message)
    }

    private func finish(clean: Bool, failure: String?, abortShrink: Bool = false) {
        guard session.active else { return }
        session.active = false
        session.generation += 1
        preservedWindow?.closeForSessionEnd()
        preservedWindow = nil
        runtime = nil
        workContextWarning = nil
        uu = UUPluginStatus()
        resetGraphics()
        resetAdminConnection()
        runningDiskID = nil
        runningDiskPath = nil
        if installedGamesSource == .liveVM {
            installedGamesSource = .cache
        }
        isRefreshingInstalledGames = false
        installedGamesRefreshTimeout?.cancel()
        installedGamesRefreshTimeout = nil
        syncAdminDiskContext(diskPath: configuredDiskPath)
        syncInstalledGamesDiskContext(diskPath: configuredDiskPath)
        reportHandler = nil
        runtimeLog?.close()
        runtimeLog = nil
        if sessionDiskFD >= 0 { close(sessionDiskFD); sessionDiskFD = -1 }
        error = failure
        state = failure == nil ? .idle : .failed
        if abortShrink { onShrinkReset?() }
        let terminateWhenSettled = clean || session.requestedStop
        if terminateWhenSettled { onTerminationWillSettle?() }
        onSettled?()
        onExit?()
        if terminateWhenSettled { onTerminateWhenSettled?() }
    }

    private func resetGraphics() {
        graphicsTimeout?.cancel()
        graphicsTimeout = nil
        graphicsRequested = nil
        graphicsApplied = nil
        graphicsError = nil
        availableGraphicsBackends = []
        graphicsOverridesTimeout?.cancel()
        graphicsOverridesTimeout = nil
        graphicsOverridesRequested = nil
        graphicsOverridesError = nil
    }

    private func receive(_ line: String, generation token: UInt64) {
        guard token == session.generation, session.active, runtime != nil else { return }
        switch line {
        case "BRINEWELL state booting": break
        case "BRINEWELL state running":
            if session.markReady() {
                state = .running
            }
        case "BRINEWELL state stopping":
            state = .stopping
        default:
            if line.hasPrefix("BRINEWELL uu ") {
                let event = String(line.dropFirst("BRINEWELL uu ".count))
                if event.hasPrefix("qrcode "), event.utf8.count <= 24_000, uu.phase == .installed,
                   let data = Data(base64Encoded: String(event.dropFirst("qrcode ".count))),
                   let identifier = UUQRCode.bindingCode(fromTerminalData: data) {
                    uu.receive("binding \(identifier)")
                } else { uu.receive(event) }
            }
            if line.hasPrefix("BRINEWELL work-context unavailable") {
                workContextWarning = WorkContextNotice.warning(for: line)
            } else if line.hasPrefix("BRINEWELL work-context pending") || line.hasPrefix("BRINEWELL work-context ready") {
                // This describes our render path, not the system's Game Mode state.
                workContextWarning = nil
            }
            if line.hasPrefix("BRINEWELL display screen "),
               let id = UInt32(line.dropFirst("BRINEWELL display screen ".count)) {
                hostDisplayID = id
            }
            if line.hasPrefix("BRINEWELL error ") {
                error = String(line.dropFirst("BRINEWELL error ".count))
                session.fatalError = true
                state = .stopping
            }
        }
    }

    private func vmExited(_ outcome: RuntimeExitOutcome, runtime rt: Runtime, generation token: UInt64) {
        guard token == session.generation, session.active else { return }
        switch outcome {
        case .reset:
            switch session.decideReset() {
            case .stop:
                rt.detachWindowForRestart()?.closeForSessionEnd()
                finish(clean: false, failure: nil, abortShrink: session.shrinkPreparation)
                return
            case .abortShrink:
                finish(clean: false, failure: String(localized: "The shrink preparation boot restarted; disk shrink was cancelled."), abortShrink: true)
                return
            case .tooManyResets:
                finish(clean: false, failure: String(localized: "The virtual machine restarted repeatedly before becoming ready."))
                return
            case .restart: break
            }
            preservedWindow = rt.detachWindowForRestart()
            resetAdminConnection()
            if installedGamesSource == .liveVM {
                installedGamesSource = .cache
            }
            isRefreshingInstalledGames = false
            installedGamesRefreshTimeout?.cancel()
            installedGamesRefreshTimeout = nil
            runtime = nil
            reportHandler = nil
            runtimeLog?.close()
            runtimeLog = nil
            state = .restarting
            let previousDirectory = runDirectory
            session.generation += 1
            let restartToken = session.generation
            Task { @MainActor [self] in
                await Task.yield()
                guard session.generation == restartToken, session.active else { return }
                if session.requestedStop { finish(clean: false, failure: nil); return }
                do {
                    let directory = URL(fileURLWithPath: "/tmp/brinewell-\(UUID().uuidString)", isDirectory: true)
                    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
                    guard let previousDirectory else { throw Failure("Previous run directory unavailable") }
                    let network = directory.appendingPathComponent("network.json")
                    try FileManager.default.copyItem(at: previousDirectory.appendingPathComponent("network.json"), to: network)
                    let gameBackends = directory.appendingPathComponent("game-graphics-backends.json")
                    try GameGraphicsBackendCodec.write(currentGameGraphicsBackends, to: gameBackends)
                    runDirectory = directory
                    runtimeLog = try RuntimeLog(url: directory.appendingPathComponent("host.log"))
                    report("BRINEWELL reboot \(previousDirectory.lastPathComponent) -> \(directory.lastPathComponent)")
                    var arguments = launchArguments
                    if let index = arguments.firstIndex(of: "--run-directory") { arguments[index + 1] = directory.path }
                    if let index = arguments.firstIndex(of: "--network-config") { arguments[index + 1] = network.path }
                    if let index = arguments.firstIndex(of: "--game-graphics-backends") { arguments[index + 1] = gameBackends.path }
                    let options = try RuntimeOptions(arguments: arguments, retainingDiskFD: sessionDiskFD)
                    try launch(options: options, existingWindow: preservedWindow)
                } catch { startFailed(error) }
            }
        case .poweroff(let status):
            let clean = status == 0 && !session.fatalError && (session.ready || session.requestedStop)
            let failure = clean ? nil : (error ?? String(localized: "The virtual machine process exited (status \(status))."))
            finish(clean: clean, failure: failure)
        case .failed(let code):
            finish(clean: false, failure: error ?? String(localized: "The virtual machine process exited (status \(code))."))
        }
    }

    func stop() {
        guard session.active, !session.requestedStop else { return }
        session.requestedStop = true
        resetAdminConnection()
        if state == .restarting { return }
        state = .stopping
        runtime?.shutdown()
    }

    func forceStop() {
        guard session.active else { return }
        if state == .restarting { stop(); return }
        session.requestedStop = true
        resetAdminConnection()
        state = .stopping
        // In-process: no separate process to SIGKILL. Tear down the runtime;
        // the guest shutdown key is best-effort, then we drop the reference so
        // the VMM thread is left to unwind (it cannot exit the launcher).
        runtime?.shutdown()
    }
}

private struct Failure: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}
