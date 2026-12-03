import CryptoKit
import Darwin
import Foundation
import Metal

public struct HostCapabilities: Codable, Sendable {
    public let logicalCPUCount: Int
    public let physicalMemoryBytes: UInt64
    public let architecture: String
    public let metalDeviceName: String?
    public let fastestCoreCount: Int?
    public var supportsHardwareRaytracing: Bool
    public let metalRecommendedWorkingSetBytes: UInt64?

    public init(logicalCPUCount: Int, physicalMemoryBytes: UInt64, architecture: String, metalDeviceName: String?,
                fastestCoreCount: Int? = nil, supportsHardwareRaytracing: Bool = false,
                metalRecommendedWorkingSetBytes: UInt64? = nil) {
        self.logicalCPUCount = logicalCPUCount
        self.physicalMemoryBytes = physicalMemoryBytes
        self.architecture = architecture
        self.metalDeviceName = metalDeviceName
        self.fastestCoreCount = fastestCoreCount
        self.supportsHardwareRaytracing = supportsHardwareRaytracing
        self.metalRecommendedWorkingSetBytes = metalRecommendedWorkingSetBytes
    }

    private enum CodingKeys: String, CodingKey {
        case logicalCPUCount, physicalMemoryBytes, architecture, metalDeviceName, fastestCoreCount
        case supportsHardwareRaytracing, metalRecommendedWorkingSetBytes
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        logicalCPUCount = try container.decode(Int.self, forKey: .logicalCPUCount)
        physicalMemoryBytes = try container.decode(UInt64.self, forKey: .physicalMemoryBytes)
        architecture = try container.decode(String.self, forKey: .architecture)
        metalDeviceName = try container.decodeIfPresent(String.self, forKey: .metalDeviceName)
        fastestCoreCount = try container.decodeIfPresent(Int.self, forKey: .fastestCoreCount)
        supportsHardwareRaytracing = try container.decodeIfPresent(Bool.self, forKey: .supportsHardwareRaytracing) ?? false
        metalRecommendedWorkingSetBytes = try container.decodeIfPresent(UInt64.self, forKey: .metalRecommendedWorkingSetBytes)
    }

    public static func detect() -> HostCapabilities {
        #if arch(arm64)
        let architecture = "arm64"
        #elseif arch(x86_64)
        let architecture = "x86_64"
        #else
        let architecture = "unknown"
        #endif
        let device = MTLCreateSystemDefaultDevice()
        return HostCapabilities(
            logicalCPUCount: ProcessInfo.processInfo.activeProcessorCount,
            physicalMemoryBytes: ProcessInfo.processInfo.physicalMemory,
            architecture: architecture,
            metalDeviceName: device?.name,
            fastestCoreCount: detectFastestCoreCount(),
            supportsHardwareRaytracing: device.map { $0.supportsFamily(.apple9) && $0.supportsRaytracing } ?? false,
            metalRecommendedWorkingSetBytes: device.map { UInt64($0.recommendedMaxWorkingSetSize) }
        )
    }

    private static func detectFastestCoreCount() -> Int? {
        guard let levelCount = positiveSysctlInt("hw.nperflevels") else { return nil }
        var performanceCoreCount: Int?
        for level in 0..<levelCount {
            let key = "hw.perflevel\(level)"
            let nameKey = "\(key).name"
            var size = 0
            guard sysctlbyname(nameKey, nil, &size, nil, 0) == 0, size > 0 else { continue }
            var name = [UInt8](repeating: 0, count: size)
            guard sysctlbyname(nameKey, &name, &size, nil, 0) == 0 else { continue }
            switch String(decoding: name.prefix { $0 != 0 }, as: UTF8.self) {
            case "Super":
                if let count = positiveSysctlInt("\(key).physicalcpu") { return count }
            case "Performance":
                performanceCoreCount = positiveSysctlInt("\(key).physicalcpu")
            default:
                continue
            }
        }
        return performanceCoreCount
    }

    private static func positiveSysctlInt(_ key: String) -> Int? {
        var value: Int32 = 0
        var size = MemoryLayout.size(ofValue: value)
        guard sysctlbyname(key, &value, &size, nil, 0) == 0, value > 0 else { return nil }
        return Int(value)
    }

    public var maximumCPUs: Int { max(1, logicalCPUCount) }

    public var maximumMemoryGiB: Int {
        let physicalGiB = Int(physicalMemoryBytes / 1_073_741_824)
        return max(1, physicalGiB - 4)
    }

    /// Formula-computed maximum GPU working-set budget in MiB for the given VM memory size.
    public func automaticGPUMemoryBudgetMiB(forMemoryGiB memoryGiB: Int) -> Int {
        let vmMiB = UInt64(max(0, memoryGiB)) * 1024
        return Int(BrinewellCore.automaticGPUMemoryBudgetMiB(
            hostPhysicalBytes: physicalMemoryBytes,
            vmMemoryMiB: vmMiB,
            metalRecommendedWorkingSetBytes: metalRecommendedWorkingSetBytes
        ))
    }

    /// Curated manual GPU memory options (in MiB), strictly capped at the formula-computed maximum.
    public func manualGPUMemoryBudgetOptionsMiB(forMemoryGiB memoryGiB: Int) -> [Int] {
        let maximumMiB = automaticGPUMemoryBudgetMiB(forMemoryGiB: memoryGiB)
        guard maximumMiB > 0 else { return [] }
        guard maximumMiB >= 1024 else { return [maximumMiB] }

        var options: [Int] = []
        // 0.5 GiB steps from 1 GiB up to 8 GiB (covers 4.5 GiB for 16 GiB Mac, 6.5 GiB, 8 GiB, etc.)
        var candidate = 1024
        while candidate <= min(maximumMiB, 8192) {
            options.append(candidate)
            candidate += 512
        }
        // 1 GiB steps from 9 GiB up to 16 GiB (covers 12 GiB for 32 GiB Mac, etc.)
        candidate = 9216
        while candidate <= min(maximumMiB, 16384) {
            options.append(candidate)
            candidate += 1024
        }
        // 2 GiB steps above 16 GiB (covers 28 GiB for 48 GiB Mac, etc.)
        candidate = 18432
        while candidate <= maximumMiB {
            options.append(candidate)
            candidate += 2048
        }
        if options.last != maximumMiB {
            options.append(maximumMiB)
        }
        return options
    }
}

/// External settings can disable ray tracing, but cannot override missing hardware support.
public func raytracingEnabled(hardwareSupported: Bool, launchEnvironment: [String: String]) -> Bool {
    guard hardwareSupported else { return false }
    if let value = launchEnvironment["NPT_CAPSET_CAPS"] {
        let trimmed = value.trimmingCharacters(in: CharacterSet(charactersIn: " \t\n\r"))
        let isHex = trimmed.hasPrefix("0x") || trimmed.hasPrefix("0X")
        let digits = isHex ? String(trimmed.dropFirst(2)) : trimmed
        let validDigits = !digits.isEmpty && digits.utf8.allSatisfy { byte in
            (0x30...0x39).contains(byte) || (isHex && ((0x41...0x46).contains(byte) || (0x61...0x66).contains(byte)))
        }
        if validDigits, let mask = UInt32(digits, radix: isHex ? 16 : 10), mask & 0x100 == 0 {
            return false
        }
    }
    let keys = ["D3DM_SUPPORT_DXR", "DMN_RAYTRACING", "NPT_CAPSET_RAYTRACING"]
    let disabledValues = ["0", "false", "off", "no"]
    return !keys.contains { key in
        guard let value = launchEnvironment[key] else { return false }
        return disabledValues.contains(value.lowercased())
    }
}

public struct GPUMemoryBudget: Equatable, Sendable {
    public enum Source: String, Equatable, Sendable {
        case automatic = "auto"
        case manual = "manual"
        case override = "override"
        case disabled = "disabled"
    }

    public static let minimumManualMiB: Int = 512

    public let budgetMiB: UInt64
    public let source: Source

    public init(budgetMiB: UInt64, source: Source) {
        self.budgetMiB = budgetMiB
        self.source = source
    }

    public static func formatMiB(_ mib: Int) -> String {
        if mib >= 1024, mib % 1024 == 0 {
            return "\(mib / 1024) GiB"
        }
        if mib >= 1024, mib % 512 == 0 {
            return "\(mib / 1024).5 GiB"
        }
        if mib >= 1024 {
            return String(format: "%.1f GiB (%d MiB)", Double(mib) / 1024.0, mib)
        }
        return "\(mib) MiB"
    }
}

private func metalRecommendedBudgetMiB(
    hostPhysicalBytes: UInt64,
    metalRecommendedWorkingSetBytes: UInt64?
) -> UInt64 {
    let hostMiB = hostPhysicalBytes >> 20
    if let bytes = metalRecommendedWorkingSetBytes, bytes >= (256 << 20) {
        return bytes >> 20
    }
    return max(256, (hostMiB * 2) / 3)
}

/// Formula-computed unified-memory GPU working-set budget in MiB for the given host and VM memory.
public func automaticGPUMemoryBudgetMiB(
    hostPhysicalBytes: UInt64,
    vmMemoryMiB: UInt64,
    metalRecommendedWorkingSetBytes: UInt64?
) -> UInt64 {
    let hostMiB = hostPhysicalBytes >> 20
    let metalMiB = metalRecommendedBudgetMiB(
        hostPhysicalBytes: hostPhysicalBytes,
        metalRecommendedWorkingSetBytes: metalRecommendedWorkingSetBytes
    )
    let osReserveMiB = min(UInt64(4096), max(min(UInt64(3584), hostMiB / 4), hostMiB / 5))
    let (reservedMiB, overflow) = osReserveMiB.addingReportingOverflow(vmMemoryMiB)
    let rawBudgetMiB = (!overflow && hostMiB > reservedMiB) ? (hostMiB - reservedMiB) : 0
    let floorMiB = min(metalMiB, UInt64(2048))
    return min(metalMiB, max(floorMiB, rawBudgetMiB))
}

/// Computes the unified-memory GPU working-set budget shared by Neptune and Venus.
/// Precedence: `NPT_GPU_BUDGET_MIB` env override > manual `configuredBudgetMiB` (clamped to formula max) > automatic formula.
/// Returns `budgetMiB == 0` only when explicitly disabled via `NPT_GPU_BUDGET_MIB=0`.
public func resolveGPUMemoryBudget(
    hostPhysicalBytes: UInt64,
    vmMemoryMiB: UInt64,
    metalRecommendedWorkingSetBytes: UInt64?,
    configuredBudgetMiB: UInt64? = nil,
    launchEnvironment: [String: String] = [:]
) -> GPUMemoryBudget {
    let metalMiB = metalRecommendedBudgetMiB(
        hostPhysicalBytes: hostPhysicalBytes,
        metalRecommendedWorkingSetBytes: metalRecommendedWorkingSetBytes
    )

    if let raw = launchEnvironment["NPT_GPU_BUDGET_MIB"]?
        .trimmingCharacters(in: CharacterSet(charactersIn: " \t\n\r")),
       !raw.isEmpty,
       raw.utf8.allSatisfy({ (0x30...0x39).contains($0) }),
       let parsed = UInt64(raw) {
        if parsed == 0 {
            return GPUMemoryBudget(budgetMiB: 0, source: .disabled)
        }
        if parsed >= UInt64(GPUMemoryBudget.minimumManualMiB) {
            return GPUMemoryBudget(budgetMiB: min(parsed, metalMiB), source: .override)
        }
    }

    let automaticMiB = automaticGPUMemoryBudgetMiB(
        hostPhysicalBytes: hostPhysicalBytes,
        vmMemoryMiB: vmMemoryMiB,
        metalRecommendedWorkingSetBytes: metalRecommendedWorkingSetBytes
    )

    if let configured = configuredBudgetMiB,
       configured >= UInt64(min(GPUMemoryBudget.minimumManualMiB, Int(automaticMiB))) {
        return GPUMemoryBudget(budgetMiB: min(configured, automaticMiB), source: .manual)
    }

    return GPUMemoryBudget(budgetMiB: automaticMiB, source: .automatic)
}

public enum GraphicsBackend: String, Codable, Sendable, CaseIterable {
    case automatic
    case neptune
    case mullion
    case venus

    public var title: String { rawValue }
    public var isConcrete: Bool { self != .automatic }
    public var requiresD3DMetalSetup: Bool { self == .automatic || self == .neptune }

    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        let value = try container.decode(String.self)
        if let backend = Self(rawValue: value) {
            self = backend
        } else {
            throw DecodingError.dataCorruptedError(in: container, debugDescription: "Invalid graphics backend: \(value)")
        }
    }
}

public struct VMSharedFolder: Codable, Equatable, Sendable {
    public let path: String
    public var readOnly: Bool

    public init(path: String, readOnly: Bool = true) {
        self.path = path
        self.readOnly = readOnly
    }

    public static func shareIdentifier(forResolvedPath resolvedPath: String) -> String {
        let url = URL(fileURLWithPath: resolvedPath)
        let volumeUUID = (try? url.resourceValues(forKeys: [.volumeUUIDStringKey]))?.volumeUUIDString
        var info = stat()
        let key: String
        if let volumeUUID, !volumeUUID.isEmpty, stat(resolvedPath, &info) == 0 {
            key = "vol\0\(volumeUUID)\0\(info.st_ino)"
        } else {
            key = "path\0\(resolvedPath)"
        }
        let digest = SHA256.hash(data: Data("brinewell-share-v1\0\(key)".utf8))
        return digest.prefix(16).map { String(format: "%02x", $0) }.joined()
    }

    public static func displayLabel(forResolvedPath resolvedPath: String) -> String {
        let component = resolvedPath == "/" ? "" : URL(fileURLWithPath: resolvedPath).lastPathComponent
        let normalized = component.precomposedStringWithCanonicalMapping
        let sanitized = String(String.UnicodeScalarView(normalized.unicodeScalars.filter {
            $0.value >= 0x20 && $0.value != 0x7f
        })).trimmingCharacters(in: .whitespacesAndNewlines)
        var label = ""
        for character in sanitized {
            guard label.utf8.count + String(character).utf8.count <= 48 else { break }
            label.append(character)
        }
        return label.isEmpty ? "Shared Folder" : label
    }

    public static func displayLabelHex(forResolvedPath resolvedPath: String) -> String {
        displayLabel(forResolvedPath: resolvedPath).utf8.map { String(format: "%02x", $0) }.joined()
    }

    fileprivate func validatePath() throws {
        guard path.hasPrefix("/"), !path.utf8.contains(0) else {
            throw ConfigurationError.invalidSharedFolderPath(path)
        }
    }

    public func resolvedPath() throws -> String {
        try validatePath()
        let url = URL(fileURLWithPath: path).resolvingSymlinksInPath()
        let files = FileManager.default
        var isDirectory: ObjCBool = false
        guard files.fileExists(atPath: url.path, isDirectory: &isDirectory), isDirectory.boolValue,
              files.isReadableFile(atPath: url.path), files.isExecutableFile(atPath: url.path) else {
            throw ConfigurationError.invalidSharedFolderPath(path)
        }
        return url.path
    }
}

public struct PendingDiskShrink: Codable, Equatable, Sendable {
    public var diskImagePath: String
    public var capacityGiB: Int
    public var bootStarted: Bool
    public var identity: SystemDiskIdentity

    public init(diskImagePath: String, capacityGiB: Int, bootStarted: Bool = false,
                identity: SystemDiskIdentity) {
        self.diskImagePath = diskImagePath
        self.capacityGiB = capacityGiB
        self.bootStarted = bootStarted
        self.identity = identity
    }
}

public struct VMConfiguration: Codable, Equatable, Sendable {
    public var diskImagePath: String?
    public var cpuCount: Int
    public var memoryGiB: Int
    /// Optional manual GPU working-set budget in MiB (`nil` uses the automatic formula).
    public var gpuMemoryBudgetMiB: Int?
    public var display: VMDisplayConfiguration
    public var graphicsBackend: GraphicsBackend
    /// Per-game graphics backend overrides keyed by Steam AppID.
    /// Entries always take precedence over `graphicsBackend`; games without an
    /// entry follow `graphicsBackend`.
    public var gameGraphicsBackends: [UInt32: GraphicsBackend]
    public var d3dMetalFrameworkPath: String?
    public var neptuneApertureMiB: Int
    public var neptuneMultiRing: Bool
    public var gameHUDLevel: GameHUDLevel
    public var gameHUDPosition: GameHUDPosition
    public var sharedFolder: VMSharedFolder?
    public var network: VMNetworkConfiguration
    public var pendingDiskShrink: PendingDiskShrink?

    public var requiresD3DMetalSetup: Bool {
        graphicsBackend.requiresD3DMetalSetup || gameGraphicsBackends.values.contains { $0.requiresD3DMetalSetup }
    }

    public var usesNeptune: Bool {
        graphicsBackend != .venus || gameGraphicsBackends.values.contains { $0 != .venus }
    }

    public init(diskImagePath: String? = nil, cpuCount: Int, memoryGiB: Int,
                gpuMemoryBudgetMiB: Int? = nil,
                graphicsBackend: GraphicsBackend = .automatic,
                gameGraphicsBackends: [UInt32: GraphicsBackend] = [:],
                d3dMetalFrameworkPath: String? = nil,
                neptuneApertureMiB: Int = 32768,
                neptuneMultiRing: Bool = false,
                gameHUDLevel: GameHUDLevel = .off,
                gameHUDPosition: GameHUDPosition = .topRight,
                display: VMDisplayConfiguration = VMDisplayConfiguration(),
                sharedFolder: VMSharedFolder? = nil,
                network: VMNetworkConfiguration = VMNetworkConfiguration(),
                pendingDiskShrink: PendingDiskShrink? = nil) {
        self.diskImagePath = diskImagePath
        self.cpuCount = cpuCount
        self.memoryGiB = memoryGiB
        self.gpuMemoryBudgetMiB = gpuMemoryBudgetMiB
        self.display = display
        self.graphicsBackend = graphicsBackend
        self.gameGraphicsBackends = gameGraphicsBackends
        self.d3dMetalFrameworkPath = d3dMetalFrameworkPath
        self.neptuneApertureMiB = neptuneApertureMiB
        self.neptuneMultiRing = neptuneMultiRing
        self.gameHUDLevel = gameHUDLevel
        self.gameHUDPosition = gameHUDPosition
        self.sharedFolder = sharedFolder
        self.network = network
        self.pendingDiskShrink = pendingDiskShrink
    }

    private enum CodingKeys: String, CodingKey {
        case diskImagePath, cpuCount, memoryGiB, gpuMemoryBudgetMiB, display, graphicsBackend
        case gameGraphicsBackends
        case d3dMetalFrameworkPath, neptuneApertureMiB, neptuneMultiRing, sharedFolder, network
        case gameHUDLevel, gameHUDPosition, pendingDiskShrink
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        diskImagePath = try container.decodeIfPresent(String.self, forKey: .diskImagePath)
        cpuCount = try container.decode(Int.self, forKey: .cpuCount)
        memoryGiB = try container.decode(Int.self, forKey: .memoryGiB)
        gpuMemoryBudgetMiB = try container.decodeIfPresent(Int.self, forKey: .gpuMemoryBudgetMiB)
        display = try container.decodeIfPresent(VMDisplayConfiguration.self, forKey: .display) ?? VMDisplayConfiguration()
        graphicsBackend = try container.decodeIfPresent(GraphicsBackend.self, forKey: .graphicsBackend) ?? .automatic
        if let rawOverrides = try container.decodeIfPresent([String: GraphicsBackend].self, forKey: .gameGraphicsBackends) {
            gameGraphicsBackends = try GameGraphicsBackendCodec.decodeDictionary(
                from: rawOverrides, codingPath: container.codingPath + [CodingKeys.gameGraphicsBackends]
            )
        } else {
            gameGraphicsBackends = [:]
        }
        d3dMetalFrameworkPath = try container.decodeIfPresent(String.self, forKey: .d3dMetalFrameworkPath)
        neptuneApertureMiB = try container.decodeIfPresent(Int.self, forKey: .neptuneApertureMiB) ?? 32768
        neptuneMultiRing = try container.decodeIfPresent(Bool.self, forKey: .neptuneMultiRing) ?? false
        if let level = try container.decodeIfPresent(GameHUDLevel.self, forKey: .gameHUDLevel) {
            gameHUDLevel = level
        } else {
            let legacy = try decoder.container(keyedBy: LegacyHUDKeys.self)
            gameHUDLevel = (try legacy.decodeIfPresent(Bool.self, forKey: .gameHUDEnabled) ?? false) ? .compact : .off
        }
        gameHUDPosition = try container.decodeIfPresent(GameHUDPosition.self, forKey: .gameHUDPosition) ?? .topRight
        sharedFolder = try container.decodeIfPresent(VMSharedFolder.self, forKey: .sharedFolder)
        network = try container.decodeIfPresent(VMNetworkConfiguration.self, forKey: .network) ?? VMNetworkConfiguration()
        // A pending shrink written without a disk identity cannot be resumed.
        pendingDiskShrink = try? container.decodeIfPresent(PendingDiskShrink.self, forKey: .pendingDiskShrink)
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encodeIfPresent(diskImagePath, forKey: .diskImagePath)
        try container.encode(cpuCount, forKey: .cpuCount)
        try container.encode(memoryGiB, forKey: .memoryGiB)
        try container.encodeIfPresent(gpuMemoryBudgetMiB, forKey: .gpuMemoryBudgetMiB)
        try container.encode(display, forKey: .display)
        try container.encode(graphicsBackend, forKey: .graphicsBackend)
        if !gameGraphicsBackends.isEmpty {
            try container.encode(GameGraphicsBackendCodec.encodeDictionary(gameGraphicsBackends), forKey: .gameGraphicsBackends)
        }
        try container.encodeIfPresent(d3dMetalFrameworkPath, forKey: .d3dMetalFrameworkPath)
        try container.encode(neptuneApertureMiB, forKey: .neptuneApertureMiB)
        try container.encode(neptuneMultiRing, forKey: .neptuneMultiRing)
        try container.encode(gameHUDLevel, forKey: .gameHUDLevel)
        try container.encode(gameHUDPosition, forKey: .gameHUDPosition)
        try container.encodeIfPresent(sharedFolder, forKey: .sharedFolder)
        try container.encode(network, forKey: .network)
        try container.encodeIfPresent(pendingDiskShrink, forKey: .pendingDiskShrink)
    }

    public static func defaults(for host: HostCapabilities) -> VMConfiguration {
        let physicalGiB = Int(host.physicalMemoryBytes / 1_073_741_824)
        let cpuCount = host.fastestCoreCount ?? max(1, host.maximumCPUs - 2)
        return VMConfiguration(
            cpuCount: min(host.maximumCPUs, max(1, cpuCount)),
            memoryGiB: min(host.maximumMemoryGiB, max(1, physicalGiB / 2))
        )
    }

    private enum LegacyHUDKeys: String, CodingKey { case gameHUDEnabled }

    public func validate(for host: HostCapabilities) throws {
        try validateSettings(for: host)
        try network.validate()
        if let diskImagePath {
            let url = URL(fileURLWithPath: diskImagePath)
            let values = try? url.resourceValues(forKeys: [.isRegularFileKey])
            guard values?.isRegularFile == true, FileManager.default.isReadableFile(atPath: diskImagePath) else {
                throw ConfigurationError.invalidDiskImagePath
            }
        }
    }

    // Saved settings remain valid when an external disk is disconnected or moved.
    // Runtime validation checks whether that disk is currently readable.
    fileprivate func validateSettings(for host: HostCapabilities) throws {
        try display.validate()
        try sharedFolder?.validatePath()
        guard (1...host.maximumCPUs).contains(cpuCount) else {
            throw ConfigurationError.invalidCPUCount(maximum: host.maximumCPUs)
        }
        guard (1...host.maximumMemoryGiB).contains(memoryGiB) else {
            throw ConfigurationError.invalidMemoryGiB(maximum: host.maximumMemoryGiB)
        }
        if let gpuMemoryBudgetMiB {
            let maximumMiB = host.automaticGPUMemoryBudgetMiB(forMemoryGiB: memoryGiB)
            let minimumMiB = min(GPUMemoryBudget.minimumManualMiB, maximumMiB)
            guard (minimumMiB...maximumMiB).contains(gpuMemoryBudgetMiB) else {
                throw ConfigurationError.invalidGPUMemoryBudget(minimumMiB: minimumMiB, maximumMiB: maximumMiB)
            }
        }
        if gameGraphicsBackends.keys.contains(0) {
            throw ConfigurationError.invalidGameGraphicsBackends
        }
        guard (8192...65536).contains(neptuneApertureMiB) else {
            throw ConfigurationError.invalidNeptuneAperture
        }
        if let d3dMetalFrameworkPath {
            guard d3dMetalFrameworkPath.hasPrefix("/") else {
                throw ConfigurationError.invalidD3DMetalFrameworkPath
            }
        }
        if let diskImagePath {
            guard diskImagePath.hasPrefix("/") else {
                throw ConfigurationError.invalidDiskImagePath
            }
        }
    }
}

private enum ConfigurationError: LocalizedError {
    case invalidCPUCount(maximum: Int)
    case invalidMemoryGiB(maximum: Int)
    case invalidGPUMemoryBudget(minimumMiB: Int, maximumMiB: Int)
    case invalidDiskImagePath
    case invalidNeptuneAperture
    case invalidGameGraphicsBackends
    case invalidD3DMetalFrameworkPath
    case invalidSharedFolderPath(String)

    var errorDescription: String? {
        switch self {
        case .invalidCPUCount(let maximum):
            return String(localized: "CPU count must be between 1 and \(maximum).")
        case .invalidMemoryGiB(let maximum):
            return String(localized: "Memory must be between 1 and \(maximum) GiB.")
        case .invalidGPUMemoryBudget(let minimumMiB, let maximumMiB):
            return String(localized: "Video memory must be between \(GPUMemoryBudget.formatMiB(minimumMiB)) and \(GPUMemoryBudget.formatMiB(maximumMiB)).")
        case .invalidDiskImagePath:
            return String(localized: "The disk image must be an absolute path to a readable regular file.")
        case .invalidNeptuneAperture:
            return String(localized: "The Neptune aperture must be between 8192 and 65536 MiB.")
        case .invalidGameGraphicsBackends:
            return String(localized: "Invalid Steam App ID.")
        case .invalidD3DMetalFrameworkPath:
            return String(localized: "The D3DMetal framework path must be absolute.")
        case .invalidSharedFolderPath(let path):
            return String(localized: "The shared folder must be an accessible local directory: \(path)")
        }
    }
}

public struct ConfigurationStore: Sendable {
    public let url: URL

    public init(url: URL) {
        self.url = url
    }

    public static func defaultURL() throws -> URL {
        let applicationSupport = try FileManager.default.url(
            for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: false
        )
        return applicationSupport.appendingPathComponent("Brinewell", isDirectory: true)
            .appendingPathComponent("configuration.json")
    }

    public static var applicationSupportDirectory: URL {
        get throws { try defaultURL().deletingLastPathComponent() }
    }

    public static var managedFrameworksDirectory: URL {
        get throws { try applicationSupportDirectory.appendingPathComponent("Frameworks", isDirectory: true) }
    }

    public static var managedD3DMetalFrameworkURL: URL {
        get throws { try managedFrameworksDirectory.appendingPathComponent("D3DMetal.framework", isDirectory: true) }
    }

    /// Serialize read-modify-write transactions across store instances and processes.
    @discardableResult
    public func update(for host: HostCapabilities = .detect(), _ transform: (inout VMConfiguration) throws -> Void) throws -> VMConfiguration {
        let directory = url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let lockURL = directory.appendingPathComponent(".\(url.lastPathComponent).lock")
        let fd = open(lockURL.path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0o600)
        guard fd >= 0 else { throw CocoaError(.fileWriteUnknown) }
        defer { close(fd) }
        while flock(fd, LOCK_EX) != 0 {
            if errno != EINTR { throw CocoaError(.fileWriteUnknown) }
        }
        defer { flock(fd, LOCK_UN) }
        var configuration: VMConfiguration
        do {
            configuration = try decode()
        } catch let error as CocoaError where error.code == .fileReadNoSuchFile {
            configuration = .defaults(for: host)
        }
        try transform(&configuration)
        try save(configuration, for: host)
        return configuration
    }

    public func load(for host: HostCapabilities) throws -> VMConfiguration {
        let data: Data
        do {
            data = try Data(contentsOf: url)
        } catch let error as CocoaError where error.code == .fileReadNoSuchFile {
            return .defaults(for: host)
        }
        let configuration = try JSONDecoder().decode(VMConfiguration.self, from: data)
        try configuration.validateSettings(for: host)
        return configuration
    }

    /// Decode the stored configuration without validating it against this host.
    ///
    /// Settings outside this host's resource limits must still be visible so
    /// their owner can correct and save them instead of losing the stored values.
    public func decode() throws -> VMConfiguration {
        let data = try Data(contentsOf: url)
        return try JSONDecoder().decode(VMConfiguration.self, from: data)
    }

    /// HUD settings can be saved while a VM is running.
    /// Read the stored configuration so unrelated in-memory settings stay untouched.
    public func setGameHUD(level: GameHUDLevel, position: GameHUDPosition, for host: HostCapabilities) throws {
        var configuration = try decode()
        configuration.gameHUDLevel = level
        configuration.gameHUDPosition = position
        try save(configuration, for: host)
    }

    /// The graphics backend preference can be saved while a VM is running.
    /// Read the stored configuration so unrelated in-memory settings stay untouched.
    public func setGraphicsBackend(_ backend: GraphicsBackend, for host: HostCapabilities) throws {
        var configuration = try decode()
        configuration.graphicsBackend = backend
        try save(configuration, for: host)
    }

    /// Per-game graphics backend overrides can be saved while a VM is running.
    public func setGameGraphicsBackends(_ overrides: [UInt32: GraphicsBackend], for host: HostCapabilities) throws {
        try update(for: host) { $0.gameGraphicsBackends = overrides }
    }

    public func save(_ configuration: VMConfiguration, for host: HostCapabilities) throws {
        try configuration.validateSettings(for: host)
        let data = try JSONEncoder().encode(configuration)
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let temporary = url.deletingLastPathComponent().appendingPathComponent(".configuration-\(UUID().uuidString).json")
        try writePrivateConfiguration(data, to: temporary)
        defer { try? FileManager.default.removeItem(at: temporary) }
        guard rename(temporary.path, url.path) == 0 else { throw CocoaError(.fileWriteUnknown) }
    }
}
