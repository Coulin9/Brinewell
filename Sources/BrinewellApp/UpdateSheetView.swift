import AppKit
import BrinewellCore
import SwiftUI

struct UpdateSheetView: View {
    @ObservedObject var updater: AppUpdater
    @ObservedObject var vm: VMProcess
    @Environment(\.dismissWindow) private var dismissWindow

    private func closeWindow() {
        updater.isPresentingSheet = false
        dismissWindow(id: "software-update")
    }

    private func formatBytes(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file)
    }

    private func formatPublishedDate(_ iso: String) -> String? {
        let formatter = ISO8601DateFormatter()
        guard let date = formatter.date(from: iso) else { return nil }
        return date.formatted(date: .abbreviated, time: .omitted)
    }

    private func stageText(_ stage: AppUpdateStage) -> String {
        switch stage {
        case .mounting: return String(localized: "Opening update image…")
        case .extracting: return String(localized: "Extracting Brinewell…")
        case .staging: return String(localized: "Preparing update…")
        case .verifying: return String(localized: "Verifying update signature…")
        }
    }

    private func manualInstallMessage(_ reason: AppUpdateInstallability) -> String {
        switch reason {
        case .readOnlyVolume:
            return String(localized: "Brinewell is running from a read-only disk image and cannot replace itself automatically. Open the downloaded disk image and drag Brinewell.app into Applications.")
        case .appTranslocated:
            return String(localized: "Brinewell is running from a temporary App Translocation location. Open the downloaded disk image and drag Brinewell.app into Applications.")
        case .notWritable:
            return String(localized: "Brinewell does not have permission to modify the current installation folder. Open the downloaded disk image to replace Brinewell.app manually.")
        case .invalidBundleLocation, .installable:
            return String(localized: "Automatic replacement is unavailable for this installation location. Open the downloaded disk image to replace Brinewell.app manually.")
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            header
            Divider()
            content
            if let blocked = updater.installBlockedMessage {
                Text(blocked)
                    .font(.callout)
                    .foregroundStyle(.orange)
            }
            Divider()
            footer
        }
        .padding(20)
        .frame(width: 520)
        .fixedSize(horizontal: false, vertical: true)
    }

    private var header: some View {
        HStack(spacing: 14) {
            Image(nsImage: NSApp.applicationIconImage)
                .resizable()
                .frame(width: 48, height: 48)
                .accessibilityHidden(true)

            VStack(alignment: .leading, spacing: 4) {
                Text(headerTitle)
                    .font(.headline)
                Text(headerSubtitle)
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
            Spacer()
        }
    }

    private var headerTitle: String {
        switch updater.phase {
        case .checking:
            return String(localized: "Checking for Updates…")
        case .upToDate:
            return String(localized: "You’re Up to Date")
        case .unsupportedOS(let manifest, _):
            return String(localized: "Brinewell \(manifest.version) Requires a Newer macOS")
        case .available:
            return String(localized: "A New Version of Brinewell Is Available")
        case .downloading(let manifest, _, _):
            return String(localized: "Downloading Brinewell \(manifest.version)…")
        case .preparing(let manifest, _):
            return String(localized: "Preparing Brinewell \(manifest.version)…")
        case .readyToInstall(let staged):
            return String(localized: "Ready to Install Brinewell \(staged.version.shortVersionString)")
        case .manualInstallReady(let manifest, _, _):
            return String(localized: "Brinewell \(manifest.version) Downloaded")
        case .waitingForVMShutdown:
            return String(localized: "Shutting Down Virtual Machine…")
        case .installing(let manifest):
            return String(localized: "Installing Brinewell \(manifest.version)…")
        case .failed:
            return String(localized: "Update Failed")
        case .idle:
            return String(localized: "Software Update")
        }
    }

    private var headerSubtitle: String {
        if let manifest = updater.activeManifest {
            var parts = [
                "\(updater.currentVersion.shortVersionString) → \(manifest.version)",
                formatBytes(manifest.asset.size),
            ]
            if let date = formatPublishedDate(manifest.publishedAt) {
                parts.append(date)
            }
            return parts.joined(separator: " · ")
        }
        return String(localized: "Current Version: \(updater.currentVersion.displayString)")
    }

    @ViewBuilder
    private var content: some View {
        switch updater.phase {
        case .idle, .checking:
            HStack(spacing: 10) {
                ProgressView().controlSize(.small)
                Text("Checking GitHub Releases for a newer version of Brinewell…")
                    .foregroundStyle(.secondary)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.vertical, 12)

        case .upToDate(let current, _):
            Text("Brinewell \(current.displayString) is currently the newest version available.")
                .foregroundStyle(.secondary)
                .padding(.vertical, 8)

        case .unsupportedOS(let manifest, let requiredOS):
            VStack(alignment: .leading, spacing: 10) {
                Text("Brinewell \(manifest.version) requires macOS \(requiredOS.displayString) or later and cannot be installed on this Mac.")
                    .foregroundStyle(.secondary)
                releaseNotesBox(for: manifest)
            }

        case .available(let manifest, let installability):
            VStack(alignment: .leading, spacing: 10) {
                if !installability.canInstallInPlace {
                    Text(manualInstallMessage(installability))
                        .font(.callout)
                        .foregroundStyle(.orange)
                }
                releaseNotesBox(for: manifest)
            }

        case .downloading(let manifest, let received, let total):
            VStack(alignment: .leading, spacing: 10) {
                if total > 0 {
                    ProgressView(value: Double(received), total: Double(total))
                } else {
                    ProgressView()
                }
                HStack {
                    Text("\(formatBytes(received)) / \(formatBytes(total))")
                        .font(.callout)
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                    Spacer()
                    if total > 0 {
                        let percent = Int((Double(received) / Double(total) * 100.0).rounded())
                        Text("\(percent)%")
                            .font(.callout)
                            .monospacedDigit()
                            .foregroundStyle(.secondary)
                    }
                }
                releaseNotesBox(for: manifest)
            }

        case .preparing(let manifest, let stage):
            VStack(alignment: .leading, spacing: 10) {
                HStack(spacing: 10) {
                    ProgressView().controlSize(.small)
                    Text(stageText(stage))
                        .foregroundStyle(.secondary)
                }
                releaseNotesBox(for: manifest)
            }

        case .readyToInstall(let staged):
            VStack(alignment: .leading, spacing: 10) {
                if vm.busy {
                    Text("The SteamOS virtual machine is currently running. Brinewell needs to shut down the virtual machine and relaunch to complete the update.")
                        .font(.callout)
                        .foregroundStyle(.orange)
                } else {
                    Text("Brinewell \(staged.version.shortVersionString) has been verified and is ready to install. Brinewell will quit briefly and reopen automatically.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                releaseNotesBox(for: staged.manifest)
            }

        case .manualInstallReady(let manifest, _, let reason):
            VStack(alignment: .leading, spacing: 10) {
                Text(manualInstallMessage(reason))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                Text("The disk image signature and checksum have been verified.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
                releaseNotesBox(for: manifest)
            }

        case .waitingForVMShutdown(let staged):
            HStack(spacing: 10) {
                ProgressView().controlSize(.small)
                Text("Waiting for the virtual machine to shut down before installing Brinewell \(staged.version.shortVersionString)…")
                    .foregroundStyle(.secondary)
            }
            .padding(.vertical, 12)

        case .installing(let manifest):
            HStack(spacing: 10) {
                ProgressView().controlSize(.small)
                Text("Replacing Brinewell with version \(manifest.version) and relaunching…")
                    .foregroundStyle(.secondary)
            }
            .padding(.vertical, 12)

        case .failed(let message, _):
            VStack(alignment: .leading, spacing: 10) {
                Text(message)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
                Link("Open GitHub Releases", destination: AppUpdateManifestVerifier.defaultReleasePageURL)
                    .font(.callout)
            }
            .padding(.vertical, 4)
        }
    }

    private struct ReleaseNoteBlock: Identifiable {
        let id: Int
        let text: String
        let isHeading: Bool
    }

    private func parseReleaseNoteBlocks(_ raw: String) -> [ReleaseNoteBlock] {
        var blocks: [ReleaseNoteBlock] = []
        var currentParagraph: [String] = []

        func flushParagraph() {
            guard !currentParagraph.isEmpty else { return }
            blocks.append(ReleaseNoteBlock(id: blocks.count, text: currentParagraph.joined(separator: " "), isHeading: false))
            currentParagraph.removeAll()
        }

        for rawLine in raw.components(separatedBy: .newlines) {
            let trimmed = rawLine.trimmingCharacters(in: .whitespaces)
            if trimmed.isEmpty {
                flushParagraph()
                continue
            }
            if trimmed.hasPrefix("#") {
                flushParagraph()
                let heading = trimmed.drop(while: { $0 == "#" }).trimmingCharacters(in: .whitespaces)
                if !heading.isEmpty {
                    blocks.append(ReleaseNoteBlock(id: blocks.count, text: heading, isHeading: true))
                }
            } else if trimmed.hasPrefix("- ") || trimmed.hasPrefix("* ") {
                flushParagraph()
                let item = String(trimmed.dropFirst(2)).trimmingCharacters(in: .whitespaces)
                currentParagraph.append("• " + item)
            } else {
                currentParagraph.append(trimmed)
            }
        }
        flushParagraph()
        return blocks
    }

    private func formattedInlineText(_ text: String) -> Text {
        if let attributed = try? AttributedString(
            markdown: text,
            options: .init(interpretedSyntax: .inlineOnlyPreservingWhitespace)
        ) {
            return Text(attributed)
        }
        return Text(text)
    }

    @ViewBuilder
    private func releaseNotesBox(for manifest: AppUpdateManifest) -> some View {
        let notes = manifest.localizedReleaseNotes()
        if !notes.isEmpty {
            let blocks = parseReleaseNoteBlocks(notes)
            VStack(alignment: .leading, spacing: 6) {
                Text("Release Notes")
                    .font(.subheadline.weight(.semibold))
                ScrollView {
                    VStack(alignment: .leading, spacing: 6) {
                        ForEach(blocks) { block in
                            if block.isHeading {
                                Text(block.text)
                                    .font(.callout.weight(.semibold))
                                    .padding(.top, block.id == 0 ? 0 : 4)
                            } else {
                                formattedInlineText(block.text)
                                    .font(.callout)
                            }
                        }
                    }
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(10)
                }
                .frame(height: 170)
                .background(Color(nsColor: .textBackgroundColor))
                .clipShape(RoundedRectangle(cornerRadius: 6))
                .overlay(
                    RoundedRectangle(cornerRadius: 6)
                        .stroke(Color.secondary.opacity(0.25), lineWidth: 1)
                )
            }
        }
        if let url = manifest.releaseNotesPageURL {
            Link("View full release notes on GitHub", destination: url)
                .font(.callout)
        }
    }

    @ViewBuilder
    private var footer: some View {
        HStack {
            switch updater.phase {
            case .idle, .upToDate, .unsupportedOS:
                Spacer()
                Button("Close") { closeWindow() }
                    .keyboardShortcut(.defaultAction)

            case .checking:
                Spacer()
                Button("Cancel") {
                    updater.cancelActiveOperation()
                    closeWindow()
                }
                .keyboardShortcut(.cancelAction)

            case .available(let manifest, let installability):
                Button("Skip This Version") {
                    updater.skipVersion(manifest)
                    closeWindow()
                }
                Spacer()
                Button("Remind Me Later") {
                    closeWindow()
                }
                .keyboardShortcut(.cancelAction)
                Button(installability.canInstallInPlace ? String(localized: "Download and Install") : String(localized: "Download Disk Image")) {
                    updater.downloadAndPrepare(manifest: manifest)
                }
                .buttonStyle(.borderedProminent)
                .keyboardShortcut(.defaultAction)

            case .downloading, .preparing:
                Spacer()
                Button("Cancel") {
                    updater.cancelActiveOperation()
                }
                .keyboardShortcut(.cancelAction)

            case .readyToInstall(let staged):
                Spacer()
                Button("Install Later") {
                    closeWindow()
                }
                .keyboardShortcut(.cancelAction)
                Button(vm.busy ? String(localized: "Shut Down VM and Install") : String(localized: "Install and Relaunch")) {
                    updater.installStagedUpdate(staged, shutdownVMIfNeeded: vm.busy)
                }
                .buttonStyle(.borderedProminent)
                .keyboardShortcut(.defaultAction)

            case .manualInstallReady(_, let dmgURL, _):
                Button("Show in Finder") {
                    updater.revealDownloadedDMG(dmgURL)
                }
                Spacer()
                Button("Close") {
                    closeWindow()
                }
                Button("Open Disk Image") {
                    updater.openDownloadedDMG(dmgURL)
                }
                .buttonStyle(.borderedProminent)
                .keyboardShortcut(.defaultAction)

            case .waitingForVMShutdown, .installing:
                Spacer()
                Text("Please wait…")
                    .font(.callout)
                    .foregroundStyle(.secondary)

            case .failed(_, let manifest):
                Spacer()
                Button("Close") {
                    closeWindow()
                }
                .keyboardShortcut(.cancelAction)
                Button("Retry") {
                    if let manifest {
                        updater.downloadAndPrepare(manifest: manifest)
                    } else {
                        updater.checkForUpdates(userInitiated: true)
                    }
                }
                .buttonStyle(.borderedProminent)
                .keyboardShortcut(.defaultAction)
            }
        }
    }
}
