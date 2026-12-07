import AppKit
import SwiftUI

@MainActor
final class FEXPrecompileOverlayView: NSVisualEffectView {
    private let hosting: NSHostingView<FEXPrecompileCard>
    private var rendered: (FEXPrecompileMessage.Phase, Int, Int, String)

    init(state: FEXPrecompileState) {
        hosting = NSHostingView(rootView: FEXPrecompileCard(state: state))
        rendered = (state.phase, state.completed, state.total, state.currentModule)
        super.init(frame: .zero)
        identifier = NSUserInterfaceItemIdentifier("fex-precompile-overlay")
        translatesAutoresizingMaskIntoConstraints = false
        material = .hudWindow
        blendingMode = .withinWindow
        self.state = .active
        appearance = NSAppearance(named: .darkAqua)
        wantsLayer = true
        layer?.cornerRadius = 10
        layer?.masksToBounds = true
        layer?.borderWidth = 1
        layer?.borderColor = NSColor.white.withAlphaComponent(0.14).cgColor
        hosting.translatesAutoresizingMaskIntoConstraints = false
        addSubview(hosting)
        NSLayoutConstraint.activate([
            hosting.leadingAnchor.constraint(equalTo: leadingAnchor),
            hosting.trailingAnchor.constraint(equalTo: trailingAnchor),
            hosting.topAnchor.constraint(equalTo: topAnchor),
            hosting.bottomAnchor.constraint(equalTo: bottomAnchor),
        ])
    }

    required init?(coder: NSCoder) { nil }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }
    func update(_ state: FEXPrecompileState) {
        let next = (state.phase, state.completed, state.total, state.currentModule)
        guard next != rendered else { return }
        rendered = next
        hosting.rootView = FEXPrecompileCard(state: state)
    }
}

struct FEXPrecompileCard: View {
    let state: FEXPrecompileState
    private let mint = Color(red: 0.52, green: 0.96, blue: 0.76)
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var phaseLabel: String {
        switch state.phase {
        case .scanning: String(localized: "Scanning modules…")
        case .proton: String(localized: "Proton Runtime")
        case .neptune: String(localized: "Graphics Runtime")
        case .game: String(localized: "Game Modules")
        case .done, .cancelled, .failed: ""
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            HStack(spacing: 7) {
                Image(systemName: "cpu").foregroundStyle(mint).accessibilityHidden(true)
                Text(String(localized: "Precompiling FEX Code Cache")).font(.system(size: 13, weight: .semibold)).lineLimit(1)
                Spacer(minLength: 4)
                if let fraction = state.fractionCompleted {
                    Text("\(state.completed) / \(state.total) · \(Int(fraction * 100))%")
                        .font(.system(size: 11, weight: .medium, design: .monospaced)).foregroundStyle(.white.opacity(0.85))
                        .lineLimit(1)
                } else {
                    ProgressView().controlSize(.small).scaleEffect(0.7).frame(width: 16, height: 16)
                }
            }
            if let fraction = state.fractionCompleted {
                ProgressView(value: fraction).tint(mint)
                    .animation(reduceMotion ? nil : .easeOut(duration: 0.2), value: fraction)
            } else {
                ProgressView().progressViewStyle(.linear).tint(mint)
            }
            HStack(spacing: 8) {
                Text(phaseLabel).lineLimit(1)
                Spacer(minLength: 4)
                Text(state.currentModule).font(.system(size: 11, design: .monospaced))
                    .lineLimit(1).truncationMode(.middle)
            }.font(.system(size: 11)).foregroundStyle(.white.opacity(0.75))
        }
        .padding(.horizontal, 16).padding(.vertical, 13)
    }
}
