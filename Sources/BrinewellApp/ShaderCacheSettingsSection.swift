import BrinewellCore
import SwiftUI

struct ShaderCacheSettingsSection: View {
    let vmBusy: Bool
    @State private var summary: ShaderCacheSummary = .empty
    @State private var loading = false
    @State private var errorMessage: String?
    @State private var showGames = false
    @State private var confirmClearAll = false

    private func formatBytes(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(min(bytes, UInt64(Int64.max))), countStyle: .file)
    }

    private func refresh() {
        guard !loading else { return }
        loading = true
        errorMessage = nil
        Task.detached(priority: .userInitiated) {
            let result = ShaderCacheManager().scan()
            await MainActor.run {
                summary = result
                loading = false
            }
        }
    }

    private func runCleanup(_ action: @escaping @Sendable (ShaderCacheManager) throws -> Void) {
        guard !vmBusy, !loading else { return }
        loading = true
        errorMessage = nil
        Task.detached(priority: .userInitiated) {
            let manager = ShaderCacheManager()
            do {
                try action(manager)
                let result = manager.scan()
                await MainActor.run {
                    summary = result
                    loading = false
                }
            } catch {
                let result = manager.scan()
                await MainActor.run {
                    summary = result
                    errorMessage = error.localizedDescription
                    loading = false
                }
            }
        }
    }

    var body: some View {
        Section("Shader Cache") {
            LabeledContent("Total Size") {
                HStack(spacing: 8) {
                    if loading { ProgressView().controlSize(.small) }
                    Text(formatBytes(summary.totalBytes))
                }
            }
            ForEach(ShaderCacheBackend.allCases) { backend in
                let bytes = summary.bytesByBackend[backend] ?? 0
                HStack {
                    Text(verbatim: backend.displayName)
                    Spacer()
                    Text(formatBytes(bytes)).foregroundStyle(.secondary)
                    if bytes > 0 {
                        Button("Clear") {
                            runCleanup { try $0.clearBackend(backend) }
                        }
                        .controlSize(.small)
                        .disabled(vmBusy || loading)
                    }
                }
            }
            if !summary.entries.isEmpty {
                DisclosureGroup("Cached Games (\(summary.entries.count))", isExpanded: $showGames) {
                    ForEach(summary.entries) { entry in
                        HStack {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(verbatim: entry.displayName)
                                Text(verbatim: entry.backend.displayName)
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer()
                            Text(formatBytes(entry.sizeBytes))
                                .foregroundStyle(.secondary)
                            Button("Clear") {
                                runCleanup { try $0.clearEntry(entry) }
                            }
                            .controlSize(.small)
                            .disabled(vmBusy || loading)
                        }
                    }
                }
            }
            if summary.legacyBytes > 0 {
                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text("Legacy & Temporary Caches")
                        Text("Old shader caches and Metal archiver temporary folders.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Text(formatBytes(summary.legacyBytes)).foregroundStyle(.secondary)
                    Button("Clean Up") {
                        runCleanup { _ = try $0.cleanLegacyAndStaleCaches() }
                    }
                    .controlSize(.small)
                    .disabled(vmBusy || loading)
                }
            }
            HStack {
                Button("Refresh") { refresh() }
                    .disabled(loading)
                Spacer()
                Button("Clear All Shader Caches", role: .destructive) {
                    confirmClearAll = true
                }
                .disabled(vmBusy || loading || summary.totalBytes == 0)
            }
            Text("Shader caches are archived per game for D3DMetal, Mullion, and KosmicKrisp to reduce shader compilation stutter on subsequent launches.")
                .font(.callout)
                .foregroundStyle(.secondary)
            if vmBusy {
                Text("Stop the virtual machine to clear shader caches.")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
            if let errorMessage {
                Text(errorMessage).foregroundStyle(.red).textSelection(.enabled)
            }
        }
        .onAppear { refresh() }
        .confirmationDialog("Clear All Shader Caches", isPresented: $confirmClearAll) {
            Button("Clear All", role: .destructive) {
                runCleanup { try $0.clearAll() }
            }
            Button("Cancel", role: .cancel) {}
        } message: {
            Text("All cached shaders for D3DMetal, Mullion, and KosmicKrisp will be deleted and recompiled on the next game launch.")
        }
    }
}
