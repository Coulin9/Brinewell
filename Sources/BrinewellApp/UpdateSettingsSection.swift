import BrinewellCore
import SwiftUI

struct UpdateSettingsSection: View {
    @ObservedObject var updater: AppUpdater
    @Environment(\.openWindow) private var openWindow

    private func formatBytes(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file)
    }

    private func stageText(_ stage: AppUpdateStage) -> String {
        switch stage {
        case .mounting: return String(localized: "Opening update image…")
        case .extracting: return String(localized: "Extracting Brinewell…")
        case .staging: return String(localized: "Preparing update…")
        case .verifying: return String(localized: "Verifying update signature…")
        }
    }

    var body: some View {
        Section("Software Update") {
            LabeledContent("Current Version", value: updater.currentVersion.displayString)
            Toggle("Automatically Check for Updates", isOn: $updater.automaticallyChecksForUpdates)

            statusView

            HStack {
                actionButtons
            }
        }
    }

    @ViewBuilder
    private var statusView: some View {
        switch updater.phase {
        case .idle:
            if let lastChecked = updater.lastCheckDate {
                Text("Last checked: \(lastChecked.formatted(date: .abbreviated, time: .shortened))")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        case .checking:
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Checking for updates…")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        case .upToDate(let current, let checkedAt):
            Text("Brinewell \(current.shortVersionString) is up to date (checked \(checkedAt.formatted(date: .omitted, time: .shortened))).")
                .font(.callout)
                .foregroundStyle(.secondary)
        case .unsupportedOS(let manifest, let requiredOS):
            Text("Brinewell \(manifest.version) is available, but requires macOS \(requiredOS.displayString) or later.")
                .font(.callout)
                .foregroundStyle(.secondary)
        case .available(let manifest, _):
            Text("Brinewell \(manifest.version) is available (\(formatBytes(manifest.asset.size))).")
                .font(.callout)
                .foregroundStyle(.primary)
        case .downloading(let manifest, let received, let total):
            VStack(alignment: .leading, spacing: 4) {
                Text("Downloading Brinewell \(manifest.version)… (\(formatBytes(received)) / \(formatBytes(total)))")
                    .font(.callout)
                if total > 0 {
                    ProgressView(value: Double(received), total: Double(total))
                } else {
                    ProgressView()
                }
            }
        case .preparing(_, let stage):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text(stageText(stage))
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        case .readyToInstall(let staged):
            Text("Brinewell \(staged.version.shortVersionString) is ready to install.")
                .font(.callout)
                .foregroundStyle(.primary)
        case .manualInstallReady(let manifest, _, _):
            Text("Brinewell \(manifest.version) has been downloaded and verified. Open the disk image to replace the app manually.")
                .font(.callout)
                .foregroundStyle(.secondary)
        case .waitingForVMShutdown(let staged):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Shutting down the virtual machine before installing Brinewell \(staged.version.shortVersionString)…")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        case .installing(let manifest):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Installing Brinewell \(manifest.version)…")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        case .failed(let message, _):
            Text(message)
                .font(.callout)
                .foregroundStyle(.red)
                .textSelection(.enabled)
        }
    }

    @ViewBuilder
    private var actionButtons: some View {
        switch updater.phase {
        case .idle, .upToDate, .unsupportedOS:
            Button("Check for Updates") {
                updater.checkForUpdates(userInitiated: true)
                openWindow(id: "software-update")
            }
        case .checking:
            Button("Cancel") {
                updater.cancelActiveOperation()
            }
        case .available(let manifest, _):
            Button("View Update…") {
                updater.openUpdateSheet()
                openWindow(id: "software-update")
            }
            Button("Download and Install") {
                updater.downloadAndPrepare(manifest: manifest)
                openWindow(id: "software-update")
            }
            .buttonStyle(.borderedProminent)
        case .downloading, .preparing:
            Button("View Progress…") {
                updater.openUpdateSheet()
                openWindow(id: "software-update")
            }
            Button("Cancel") {
                updater.cancelActiveOperation()
            }
        case .readyToInstall(let staged):
            Button("Install and Relaunch") {
                updater.installStagedUpdate(staged, shutdownVMIfNeeded: false)
                if updater.isPresentingSheet {
                    openWindow(id: "software-update")
                }
            }
            .buttonStyle(.borderedProminent)
            Button("Details…") {
                updater.openUpdateSheet()
                openWindow(id: "software-update")
            }
        case .manualInstallReady(_, let dmgURL, _):
            Button("Open Disk Image") {
                updater.openDownloadedDMG(dmgURL)
            }
            .buttonStyle(.borderedProminent)
            Button("Show in Finder") {
                updater.revealDownloadedDMG(dmgURL)
            }
        case .waitingForVMShutdown, .installing:
            EmptyView()
        case .failed(_, let manifest):
            Button("Retry") {
                if let manifest {
                    updater.downloadAndPrepare(manifest: manifest)
                } else {
                    updater.checkForUpdates(userInitiated: true)
                }
            }
            if manifest != nil {
                Button("Check Again") {
                    updater.checkForUpdates(userInitiated: true)
                }
            }
        }
    }
}
