import CryptoKit
import Foundation

public struct AppUpdateEnvelope: Codable, Sendable, Equatable {
    public let schemaVersion: Int
    public let keyID: String
    public let payload: String
    public let signature: String

    public init(schemaVersion: Int = 1, keyID: String, payload: String, signature: String) {
        self.schemaVersion = schemaVersion
        self.keyID = keyID
        self.payload = payload
        self.signature = signature
    }
}

public struct AppUpdateAsset: Codable, Sendable, Equatable {
    public let name: String
    public let url: String
    public let size: Int64
    public let sha256: String

    public init(name: String, url: String, size: Int64, sha256: String) {
        self.name = name
        self.url = url
        self.size = size
        self.sha256 = sha256
    }

    public var normalizedSHA256: String {
        sha256.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
    }
}

public struct AppUpdateManifest: Codable, Sendable, Equatable {
    public let schemaVersion: Int
    public let channel: String
    public let version: String
    public let build: Int
    public let publishedAt: String
    public let minimumMacOS: String
    public let releaseNotesURL: String
    public let releaseNotes: [String: String]
    public let asset: AppUpdateAsset

    public init(
        schemaVersion: Int = 1,
        channel: String = "stable",
        version: String,
        build: Int,
        publishedAt: String,
        minimumMacOS: String,
        releaseNotesURL: String,
        releaseNotes: [String: String],
        asset: AppUpdateAsset
    ) {
        self.schemaVersion = schemaVersion
        self.channel = channel
        self.version = version
        self.build = build
        self.publishedAt = publishedAt
        self.minimumMacOS = minimumMacOS
        self.releaseNotesURL = releaseNotesURL
        self.releaseNotes = releaseNotes
        self.asset = asset
    }

    public var appVersion: AppVersion? {
        guard build > 0 else { return nil }
        return AppVersion.parse(shortVersion: version, build: String(build))
    }

    public var minimumOSRequirement: OSVersionRequirement? {
        OSVersionRequirement.parse(minimumMacOS)
    }

    public var assetURL: URL? {
        URL(string: asset.url)
    }

    public var releaseNotesPageURL: URL? {
        releaseNotesURL.isEmpty ? nil : URL(string: releaseNotesURL)
    }

    /// Selects release notes matching the preferred language order (`zh-Hans` / `en`).
    public func localizedReleaseNotes(preferredLanguages: [String] = Locale.preferredLanguages) -> String {
        for language in preferredLanguages {
            let normalized = language.lowercased()
            if let exact = releaseNotes[language], !exact.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                return exact
            }
            if normalized.hasPrefix("zh"),
               let chinese = releaseNotes["zh-Hans"] ?? releaseNotes["zh"],
               !chinese.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                return chinese
            }
            if normalized.hasPrefix("en"),
               let english = releaseNotes["en"],
               !english.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                return english
            }
        }
        if let english = releaseNotes["en"], !english.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return english
        }
        if let chinese = releaseNotes["zh-Hans"], !chinese.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return chinese
        }
        return releaseNotes.values.first(where: { !$0.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty }) ?? ""
    }
}

public enum AppUpdateManifestError: LocalizedError, Sendable, Equatable {
    case manifestTooLarge
    case invalidEnvelope
    case unsupportedSchema(Int)
    case untrustedKey(String)
    case invalidSignature
    case invalidManifest(String)
    case unsupportedChannel(String)
    case disallowedURL(String)

    public var errorDescription: String? {
        switch self {
        case .manifestTooLarge:
            return String(localized: "The update manifest is unexpectedly large.")
        case .invalidEnvelope:
            return String(localized: "The update manifest format is invalid.")
        case .unsupportedSchema(let version):
            return String(localized: "This version of Brinewell cannot read update manifest schema \(version).")
        case .untrustedKey(let keyID):
            return String(localized: "The update manifest was signed with an unrecognized key (\(keyID)).")
        case .invalidSignature:
            return String(localized: "The update manifest signature could not be verified.")
        case .invalidManifest(let detail):
            return String(localized: "The update manifest is invalid: \(detail)")
        case .unsupportedChannel(let channel):
            return String(localized: "Unsupported update channel: \(channel).")
        case .disallowedURL(let url):
            return String(localized: "The update URL is not from an allowed host: \(url)")
        }
    }
}

public struct AppUpdateManifestVerifier: Sendable {
    public static let defaultFeedURL = URL(string: "https://github.com/Coulin9/Brinewell/releases/latest/download/update.json")!
    public static let defaultReleasePageURL = URL(string: "https://github.com/Coulin9/Brinewell/releases")!
    public static let defaultKeyID = "brinewell-release-2026-v1"
    public static let defaultTrustedPublicKeys: [String: String] = [
        defaultKeyID: "u6ZJhiz3k3j2lVMAL7/hRIjpuC4jFHY3gXtc1CKTUZg="
    ]
    public static let maximumManifestBytes = 1024 * 1024
    public static let maximumAssetBytes: Int64 = 2 * 1024 * 1024 * 1024

    public let trustedPublicKeys: [String: String]
    public let customFeedOrigin: URL?

    public init(
        trustedPublicKeys: [String: String] = Self.defaultTrustedPublicKeys,
        customFeedOrigin: URL? = nil
    ) {
        self.trustedPublicKeys = trustedPublicKeys
        self.customFeedOrigin = customFeedOrigin
    }

    /// Validates that a manifest, redirect, or download URL uses an allowed scheme and host.
    public static func isAllowedURL(_ url: URL, customFeedOrigin: URL? = nil) -> Bool {
        guard url.user == nil, url.password == nil,
              let scheme = url.scheme?.lowercased(),
              let host = url.host?.lowercased(), !host.isEmpty else {
            return false
        }
        if let origin = customFeedOrigin,
           let originScheme = origin.scheme?.lowercased(),
           let originHost = origin.host?.lowercased(),
           scheme == originScheme,
           host == originHost,
           effectivePort(url) == effectivePort(origin) {
            if originScheme == "https" { return true }
            if originScheme == "http" && isLoopbackHost(originHost) { return true }
            return false
        }
        guard scheme == "https", url.port == nil || url.port == 443 else {
            return false
        }
        if host == "github.com" { return true }
        if host.hasSuffix(".githubusercontent.com") && host.count > ".githubusercontent.com".count {
            return true
        }
        return false
    }

    public static func isLoopbackHost(_ host: String) -> Bool {
        let lower = host.lowercased()
        return lower == "127.0.0.1" || lower == "localhost" || lower == "::1"
    }

    private static func effectivePort(_ url: URL) -> Int? {
        if let port = url.port { return port }
        switch url.scheme?.lowercased() {
        case "https": return 443
        case "http": return 80
        default: return nil
        }
    }

    /// Verifies the Ed25519 signature over the exact raw payload bytes BEFORE decoding JSON.
    public func verifyAndDecode(_ envelopeData: Data) throws -> AppUpdateManifest {
        guard !envelopeData.isEmpty, envelopeData.count <= Self.maximumManifestBytes else {
            throw AppUpdateManifestError.manifestTooLarge
        }
        let envelope: AppUpdateEnvelope
        do {
            envelope = try JSONDecoder().decode(AppUpdateEnvelope.self, from: envelopeData)
        } catch {
            throw AppUpdateManifestError.invalidEnvelope
        }
        guard envelope.schemaVersion == 1 else {
            throw AppUpdateManifestError.unsupportedSchema(envelope.schemaVersion)
        }
        guard let encodedKey = trustedPublicKeys[envelope.keyID],
              let keyBytes = Data(base64Encoded: encodedKey.trimmingCharacters(in: .whitespacesAndNewlines)),
              let publicKey = try? Curve25519.Signing.PublicKey(rawRepresentation: keyBytes) else {
            throw AppUpdateManifestError.untrustedKey(envelope.keyID)
        }
        guard let payloadData = Data(base64Encoded: envelope.payload),
              !payloadData.isEmpty,
              payloadData.count <= Self.maximumManifestBytes,
              let signatureData = Data(base64Encoded: envelope.signature),
              signatureData.count == 64 else {
            throw AppUpdateManifestError.invalidSignature
        }
        guard publicKey.isValidSignature(signatureData, for: payloadData) else {
            throw AppUpdateManifestError.invalidSignature
        }

        let manifest: AppUpdateManifest
        do {
            manifest = try JSONDecoder().decode(AppUpdateManifest.self, from: payloadData)
        } catch {
            throw AppUpdateManifestError.invalidManifest(error.localizedDescription)
        }
        guard manifest.schemaVersion == 1 else {
            throw AppUpdateManifestError.unsupportedSchema(manifest.schemaVersion)
        }
        guard manifest.channel == "stable" else {
            throw AppUpdateManifestError.unsupportedChannel(manifest.channel)
        }
        guard manifest.build > 0, manifest.appVersion != nil else {
            throw AppUpdateManifestError.invalidManifest("invalid version or build number")
        }
        guard manifest.minimumOSRequirement != nil else {
            throw AppUpdateManifestError.invalidManifest("invalid minimumMacOS")
        }
        let assetName = manifest.asset.name
        guard !assetName.isEmpty,
              assetName.lowercased().hasSuffix(".dmg"),
              !assetName.contains("/"),
              !assetName.contains("\\"),
              !assetName.contains(".."),
              !assetName.hasPrefix(".") else {
            throw AppUpdateManifestError.invalidManifest("invalid asset filename")
        }
        guard manifest.asset.size > 0, manifest.asset.size <= Self.maximumAssetBytes else {
            throw AppUpdateManifestError.invalidManifest("invalid asset size")
        }
        let sha = manifest.asset.normalizedSHA256
        guard sha.count == 64, sha.utf8.allSatisfy({
            (0x30...0x39).contains($0) || (0x61...0x66).contains($0)
        }) else {
            throw AppUpdateManifestError.invalidManifest("invalid asset sha256")
        }
        guard let assetURL = manifest.assetURL, Self.isAllowedURL(assetURL, customFeedOrigin: customFeedOrigin) else {
            throw AppUpdateManifestError.disallowedURL(manifest.asset.url)
        }
        if !manifest.releaseNotesURL.isEmpty {
            guard let notesURL = manifest.releaseNotesPageURL,
                  Self.isAllowedURL(notesURL, customFeedOrigin: customFeedOrigin) else {
                throw AppUpdateManifestError.disallowedURL(manifest.releaseNotesURL)
            }
        }
        return manifest
    }

    /// Produces a signed envelope JSON document for tests and release tooling.
    public static func signEnvelope(
        manifest: AppUpdateManifest,
        keyID: String,
        privateKey: Curve25519.Signing.PrivateKey
    ) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let payloadData = try encoder.encode(manifest)
        let signature = try privateKey.signature(for: payloadData)
        let envelope = AppUpdateEnvelope(
            schemaVersion: 1,
            keyID: keyID,
            payload: payloadData.base64EncodedString(),
            signature: signature.base64EncodedString()
        )
        let envelopeEncoder = JSONEncoder()
        envelopeEncoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try envelopeEncoder.encode(envelope)
    }
}
