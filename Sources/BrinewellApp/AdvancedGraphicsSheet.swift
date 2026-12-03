import BrinewellCore
import SwiftUI

func graphicsBackendLabel(_ backend: GraphicsBackend) -> String {
    switch backend {
    case .automatic: String(localized: "Automatic")
    case .neptune: "Neptune / D3DMetal"
    case .mullion: "Neptune / Mullion"
    case .venus: String(localized: "Venus Only")
    }
}

struct AdvancedGraphicsSheet: View {
    @ObservedObject var model: AppModel
    @ObservedObject var vm: VMProcess
    @Environment(\.dismiss) private var dismiss
    @State private var searchText = ""
    @State private var customizedOnly = false
    @State private var confirmResetAll = false

    private struct GameRow: Identifiable {
        let appID: UInt32
        let name: String
        let installed: Bool
        var id: UInt32 { appID }
    }

    private var canEdit: Bool {
        !model.deployment.busy && !model.diskResizing && !model.d3dMetalDeployment.isActive
            && (!vm.busy || vm.state == .running)
    }

    private var overrides: [UInt32: GraphicsBackend] {
        model.configuration.gameGraphicsBackends
    }

    private var installedRows: [GameRow] {
        vm.installedGames.map { GameRow(appID: $0.appID, name: $0.name, installed: true) }
    }

    private var orphanedRows: [GameRow] {
        let installedIDs = Set(vm.installedGames.map(\.appID))
        return overrides.keys
            .filter { !installedIDs.contains($0) }
            .map { appID in
                let name = vm.installedGamesKnownNames[appID] ?? String(localized: "Steam App \(String(appID))")
                return GameRow(appID: appID, name: name, installed: false)
            }
            .sorted {
                let order = $0.name.localizedCaseInsensitiveCompare($1.name)
                if order != .orderedSame { return order == .orderedAscending }
                return $0.appID < $1.appID
            }
    }

    private var filteredInstalledRows: [GameRow] {
        filterRows(installedRows)
    }

    private var filteredOrphanedRows: [GameRow] {
        filterRows(orphanedRows)
    }

    private func filterRows(_ rows: [GameRow]) -> [GameRow] {
        let query = searchText.trimmingCharacters(in: .whitespacesAndNewlines)
        return rows.filter { row in
            if customizedOnly && overrides[row.appID] == nil { return false }
            guard !query.isEmpty else { return true }
            return row.name.localizedCaseInsensitiveContains(query)
                || String(row.appID).contains(query)
        }
    }

    private func selectionBinding(for appID: UInt32) -> Binding<GraphicsBackend?> {
        Binding(
            get: { model.configuration.gameGraphicsBackends[appID] },
            set: { newValue in
                var updated = model.configuration.gameGraphicsBackends
                if let newValue {
                    updated[appID] = newValue
                } else {
                    updated.removeValue(forKey: appID)
                }
                guard updated != model.configuration.gameGraphicsBackends else { return }
                model.setGameGraphicsBackends(updated)
            }
        )
    }

    private var canRefresh: Bool {
        !vm.isRefreshingInstalledGames && (vm.state == .running || (!vm.busy && model.configuration.diskImagePath != nil))
    }

    private func triggerRefresh() {
        vm.refreshInstalledGames(
            diskPath: model.configuration.diskImagePath,
            sharedFolder: model.configuration.sharedFolder
        )
    }

    var body: some View {
        VStack(spacing: 0) {
            header
            Divider()
            toolbar
            statusBanners
            Divider()
            content
            Divider()
            footer
        }
        .frame(width: 620, height: 540)
        .background(.regularMaterial)
        .onAppear {
            vm.syncInstalledGamesDiskContext(diskPath: model.configuration.diskImagePath)
            vm.clearGraphicsOverridesError()
            triggerRefresh()
        }
        .onChange(of: vm.state) { _, state in
            if state == .running || state == .idle {
                triggerRefresh()
            }
        }
        .confirmationDialog("Reset All Per-Game Backends", isPresented: $confirmResetAll) {
            Button("Reset All", role: .destructive) {
                model.setGameGraphicsBackends([:])
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("All per-game graphics backend overrides will be cleared and games will follow the global backend.")
        }
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 10) {
                Image(systemName: "slider.horizontal.3").accessibilityHidden(true)
                Text("Per-Game Graphics Backend").font(.headline)
                Spacer()
            }
            Text("Global backend: \(graphicsBackendLabel(model.configuration.graphicsBackend)). Games without a manual selection follow the global backend; per-game selections always take precedence.")
                .font(.callout)
                .foregroundStyle(.secondary)
            if vm.state == .running {
                Text("Changes apply to the next game launch.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 16)
    }

    private var toolbar: some View {
        HStack(spacing: 10) {
            HStack(spacing: 6) {
                Image(systemName: "magnifyingglass")
                    .foregroundStyle(.secondary)
                    .accessibilityHidden(true)
                TextField("Search games or AppID…", text: $searchText)
                    .textFieldStyle(.plain)
                if !searchText.isEmpty {
                    Button {
                        searchText = ""
                    } label: {
                        Image(systemName: "xmark.circle.fill")
                            .foregroundStyle(.secondary)
                    }
                    .buttonStyle(.plain)
                }
            }
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 6))
            .overlay(RoundedRectangle(cornerRadius: 6).stroke(Color.secondary.opacity(0.25), lineWidth: 1))

            Toggle("Customized Only", isOn: $customizedOnly)
                .toggleStyle(.checkbox)
                .disabled(overrides.isEmpty && !customizedOnly)

            Button {
                triggerRefresh()
            } label: {
                if vm.isRefreshingInstalledGames {
                    ProgressView().controlSize(.small)
                } else {
                    Label("Refresh", systemImage: "arrow.clockwise")
                }
            }
            .disabled(!canRefresh)
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 10)
    }

    @ViewBuilder
    private var statusBanners: some View {
        VStack(alignment: .leading, spacing: 6) {
            if vm.state != .running {
                if model.configuration.diskImagePath == nil {
                    Text("Select a SteamOS system disk to load installed Steam games.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                } else if vm.installedGamesSource == .diskImage {
                    if vm.offlineDiskNeedsRecovery {
                        Text("The disk image was not cleanly unmounted; start the virtual machine if recently installed games are missing.")
                            .font(.callout)
                            .foregroundStyle(.orange)
                    }
                    if !vm.offlineInaccessibleLibraries.isEmpty {
                        Text("Some Steam libraries are currently unavailable (for example, a disconnected external drive).")
                            .font(.callout)
                            .foregroundStyle(.orange)
                    }
                } else if vm.installedGamesSource == .cache, let syncedAt = vm.installedGamesSyncedAt {
                    Text("Showing games from the last VM session (\(syncedAt.formatted(date: .abbreviated, time: .shortened))). Start the virtual machine to refresh.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
            } else if !vm.availableGraphicsBackends.isEmpty && !vm.availableGraphicsBackends.contains(.neptune) {
                Text("D3DMetal is unavailable in this VM session. Configure D3DMetal and restart the virtual machine to use Automatic or Neptune / D3DMetal.")
                    .font(.callout)
                    .foregroundStyle(.orange)
            }
            if let error = vm.installedGamesScanError {
                Text(error)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
            }
            if let error = vm.graphicsOverridesError {
                Text(error)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
            }
            if let error = model.saveError {
                Text(error)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .textSelection(.enabled)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 20)
        .padding(.bottom, hasBanner ? 10 : 0)
    }

    private var hasBanner: Bool {
        if vm.state != .running {
            if model.configuration.diskImagePath == nil { return true }
            if vm.installedGamesSource == .diskImage && (vm.offlineDiskNeedsRecovery || !vm.offlineInaccessibleLibraries.isEmpty) { return true }
            if vm.installedGamesSource == .cache && vm.installedGamesSyncedAt != nil { return true }
        } else if !vm.availableGraphicsBackends.isEmpty && !vm.availableGraphicsBackends.contains(.neptune) {
            return true
        }
        return vm.installedGamesScanError != nil
            || vm.graphicsOverridesError != nil
            || model.saveError != nil
    }

    @ViewBuilder
    private var content: some View {
        if installedRows.isEmpty && orphanedRows.isEmpty {
            VStack(spacing: 10) {
                Spacer()
                if vm.isRefreshingInstalledGames {
                    ProgressView("Loading installed games…")
                } else if vm.state != .running && model.configuration.diskImagePath == nil {
                    Text("No disk selected")
                        .font(.headline)
                    Text("Select a SteamOS system disk to load installed Steam games.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                } else {
                    Text("No installed Steam games found.")
                        .font(.headline)
                    Text("Install games in SteamOS, then click Refresh.")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                Spacer()
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .padding(20)
        } else if filteredInstalledRows.isEmpty && filteredOrphanedRows.isEmpty {
            VStack {
                Spacer()
                Text("No matching games.")
                    .foregroundStyle(.secondary)
                Spacer()
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
        } else {
            List {
                if !filteredInstalledRows.isEmpty {
                    Section("Installed Games (\(filteredInstalledRows.count))") {
                        ForEach(filteredInstalledRows) { row in
                            gameRowView(row)
                        }
                    }
                }
                if !filteredOrphanedRows.isEmpty {
                    Section("Other Configured Games (\(filteredOrphanedRows.count))") {
                        ForEach(filteredOrphanedRows) { row in
                            gameRowView(row)
                        }
                    }
                }
            }
            .listStyle(.inset)
            .scrollContentBackground(.hidden)
        }
    }

    private func gameRowView(_ row: GameRow) -> some View {
        let isCustomized = overrides[row.appID] != nil
        return HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 6) {
                    Text(verbatim: row.name)
                        .fontWeight(isCustomized ? .medium : .regular)
                        .lineLimit(1)
                    if !row.installed {
                        Text("Not Installed")
                            .font(.caption2)
                            .padding(.horizontal, 5)
                            .padding(.vertical, 1)
                            .background(Color.secondary.opacity(0.15), in: Capsule())
                            .foregroundStyle(.secondary)
                    }
                }
                Text("AppID \(String(row.appID))")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .monospacedDigit()
            }
            Spacer(minLength: 12)
            Picker("", selection: selectionBinding(for: row.appID)) {
                Text("Follow Global").tag(Optional<GraphicsBackend>.none)
                Divider()
                Text("Automatic").tag(Optional<GraphicsBackend>.some(.automatic))
                Text("Neptune / D3DMetal").tag(Optional<GraphicsBackend>.some(.neptune))
                Text("Neptune / Mullion").tag(Optional<GraphicsBackend>.some(.mullion))
                Text("Venus Only").tag(Optional<GraphicsBackend>.some(.venus))
            }
            .labelsHidden()
            .frame(width: 195)
            .disabled(!canEdit)
        }
        .padding(.vertical, 2)
    }

    private var footer: some View {
        HStack {
            if !overrides.isEmpty {
                Button("Reset All", role: .destructive) {
                    confirmResetAll = true
                }
                .disabled(!canEdit)
            }
            Spacer()
            if overrides.count == 1 {
                Text("1 game customized")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            } else if overrides.count > 1 {
                Text("\(overrides.count) games customized")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
            Button("Done") { dismiss() }
                .keyboardShortcut(.defaultAction)
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 14)
    }
}
