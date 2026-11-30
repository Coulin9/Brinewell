import Foundation

struct FEXPrecompileMessage: Decodable {
    enum Phase: String, Decodable {
        case scanning, proton, neptune, game, done, cancelled, failed
        var isTerminal: Bool { self == .done || self == .cancelled || self == .failed }
    }

    let v: Int
    let runId: String
    let appId: String
    let phase: Phase
    let completed: Int
    let total: Int
    let current: String

    enum CodingKeys: String, CodingKey {
        case v, phase, completed, total, current
        case runId = "run_id", appId = "app_id"
    }

    init?(line: String) {
        let prefix = "fex-precompile "
        guard line.hasPrefix(prefix), let data = String(line.dropFirst(prefix.count)).data(using: .utf8),
              let message = try? JSONDecoder().decode(Self.self, from: data),
              message.v == 1, !message.runId.isEmpty, !message.appId.isEmpty,
              message.completed >= 0, message.total >= 0 else { return nil }
        self = message
    }
}

struct FEXPrecompileState {
    private(set) var runId: String?
    private(set) var appId = ""
    private(set) var phase: FEXPrecompileMessage.Phase = .scanning
    private(set) var completed = 0
    private(set) var total = 0
    private(set) var currentModule = ""
    private(set) var lastUpdatedAt: Date?
    private var finishedRuns: Set<String> = []

    var fractionCompleted: Double? {
        guard runId != nil, phase != .scanning, total > 0 else { return nil }
        return min(1, max(0, Double(completed) / Double(total)))
    }

    mutating func receive(_ message: FEXPrecompileMessage, at now: Date = Date()) {
        guard !finishedRuns.contains(message.runId) else { return }
        if message.phase.isTerminal {
            finishedRuns.insert(message.runId)
            if runId == message.runId { clearActive() }
            return
        }
        if runId != message.runId {
            if let runId { finishedRuns.insert(runId) }
            clearActive()
            runId = message.runId
            appId = message.appId
        }
        guard appId == message.appId else { return }
        let order: [FEXPrecompileMessage.Phase] = [.scanning, .proton, .neptune, .game]
        guard let incoming = order.firstIndex(of: message.phase),
              let existing = order.firstIndex(of: phase), incoming >= existing else { return }
        phase = message.phase
        total = max(total, message.total)
        completed = min(total, max(completed, message.completed))
        // Guest paths and control characters must not leak into the HUD.
        let filename = message.current.replacingOccurrences(of: "\\", with: "/").split(separator: "/").last.map(String.init) ?? ""
        currentModule = String(filename.unicodeScalars.filter { !CharacterSet.controlCharacters.contains($0) }.prefix(255))
        lastUpdatedAt = now
    }

    mutating func expire(at now: Date = Date()) {
        if let lastUpdatedAt, now.timeIntervalSince(lastUpdatedAt) >= 15 { reset() }
    }

    mutating func reset() {
        if let runId { finishedRuns.insert(runId) }
        clearActive()
    }

    private mutating func clearActive() {
        runId = nil
        appId = ""
        phase = .scanning
        completed = 0
        total = 0
        currentModule = ""
        lastUpdatedAt = nil
    }
}
