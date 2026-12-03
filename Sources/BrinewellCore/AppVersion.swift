import Foundation

/// Semantic application version paired with a monotonic bundle build number.
public struct AppVersion: Sendable, Equatable, Hashable, Comparable, Codable {
    public let major: Int
    public let minor: Int
    public let patch: Int
    public let build: Int

    public init(major: Int, minor: Int, patch: Int, build: Int = 0) {
        self.major = major
        self.minor = minor
        self.patch = patch
        self.build = build
    }

    public var shortVersionString: String {
        "\(major).\(minor).\(patch)"
    }

    public var displayString: String {
        build > 0 ? "\(shortVersionString) (\(build))" : shortVersionString
    }

    public static func < (lhs: Self, rhs: Self) -> Bool {
        if lhs.major != rhs.major { return lhs.major < rhs.major }
        if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
        if lhs.patch != rhs.patch { return lhs.patch < rhs.patch }
        return lhs.build < rhs.build
    }

    /// Parses a stable numeric version string (`MAJOR.MINOR` or `MAJOR.MINOR.PATCH`,
    /// optional leading `v`) and optional non-negative integer build number.
    public static func parse(shortVersion: String, build: String? = nil) -> AppVersion? {
        let trimmed = shortVersion.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        let normalized = trimmed.hasPrefix("v") || trimmed.hasPrefix("V")
            ? String(trimmed.dropFirst())
            : trimmed
        let parts = normalized.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 2 || parts.count == 3 else { return nil }
        var numbers: [Int] = []
        numbers.reserveCapacity(3)
        for part in parts {
            guard !part.isEmpty, part.utf8.allSatisfy({ (0x30...0x39).contains($0) }),
                  let value = Int(part), value >= 0 else {
                return nil
            }
            numbers.append(value)
        }
        let parsedBuild: Int
        if let build {
            let trimmedBuild = build.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmedBuild.isEmpty, trimmedBuild.utf8.allSatisfy({ (0x30...0x39).contains($0) }),
                  let value = Int(trimmedBuild), value >= 0 else {
                return nil
            }
            parsedBuild = value
        } else {
            parsedBuild = 0
        }
        return AppVersion(
            major: numbers[0],
            minor: numbers[1],
            patch: numbers.count == 3 ? numbers[2] : 0,
            build: parsedBuild
        )
    }

    public static func current(from bundle: Bundle = .main) -> AppVersion? {
        guard let short = bundle.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String else {
            return nil
        }
        let build = bundle.object(forInfoDictionaryKey: "CFBundleVersion") as? String
        return parse(shortVersion: short, build: build)
    }
}

/// Minimum macOS version requirement (`MAJOR`, `MAJOR.MINOR`, or `MAJOR.MINOR.PATCH`).
public struct OSVersionRequirement: Sendable, Equatable, Hashable, Comparable, Codable {
    public let major: Int
    public let minor: Int
    public let patch: Int

    public init(major: Int, minor: Int = 0, patch: Int = 0) {
        self.major = major
        self.minor = minor
        self.patch = patch
    }

    public var displayString: String {
        patch == 0 ? "\(major).\(minor)" : "\(major).\(minor).\(patch)"
    }

    public static func < (lhs: Self, rhs: Self) -> Bool {
        if lhs.major != rhs.major { return lhs.major < rhs.major }
        if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
        return lhs.patch < rhs.patch
    }

    public static func parse(_ string: String) -> OSVersionRequirement? {
        let trimmed = string.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        let parts = trimmed.split(separator: ".", omittingEmptySubsequences: false)
        guard (1...3).contains(parts.count) else { return nil }
        var numbers: [Int] = []
        for part in parts {
            guard !part.isEmpty, part.utf8.allSatisfy({ (0x30...0x39).contains($0) }),
                  let value = Int(part), value >= 0 else {
                return nil
            }
            numbers.append(value)
        }
        return OSVersionRequirement(
            major: numbers[0],
            minor: numbers.count > 1 ? numbers[1] : 0,
            patch: numbers.count > 2 ? numbers[2] : 0
        )
    }

    public static func current() -> OSVersionRequirement {
        let os = ProcessInfo.processInfo.operatingSystemVersion
        return OSVersionRequirement(major: os.majorVersion, minor: os.minorVersion, patch: os.patchVersion)
    }

    public func isSatisfied(by current: OSVersionRequirement = .current()) -> Bool {
        current >= self
    }
}
