import CryptoKit
import Darwin
import Foundation
import Network

public enum AppUpdateCheckResult: Sendable, Equatable {
    case upToDate(current: AppVersion, latest: AppUpdateManifest)
    case updateAvailable(current: AppVersion, manifest: AppUpdateManifest)
    case unsupportedOS(current: AppVersion, manifest: AppUpdateManifest, requiredOS: OSVersionRequirement)
}

public enum AppUpdateClientError: LocalizedError, Sendable, Equatable {
    case invalidFeedURL(String)
    case httpError(Int)
    case manifestTooLarge
    case unexpectedResponse
    case downloadIncomplete
    case checksumMismatch
    case fileWriteFailed(String)

    public var errorDescription: String? {
        switch self {
        case .invalidFeedURL(let url):
            return String(localized: "Invalid update feed URL: \(url)")
        case .httpError(let code):
            return String(localized: "Update server returned HTTP \(code).")
        case .manifestTooLarge:
            return String(localized: "The update manifest is unexpectedly large.")
        case .unexpectedResponse:
            return String(localized: "The update server returned an unexpected response.")
        case .downloadIncomplete:
            return String(localized: "The update download is incomplete. Try again to resume.")
        case .checksumMismatch:
            return String(localized: "The downloaded update failed integrity verification.")
        case .fileWriteFailed(let reason):
            return String(localized: "Could not save the update file: \(reason)")
        }
    }
}

private final class AllowedRedirectDelegate: NSObject, URLSessionTaskDelegate, @unchecked Sendable {
    let customFeedOrigin: URL?
    private let lock = NSLock()
    private var _rejectedURL: String?

    var rejectedURL: String? {
        lock.withLock { _rejectedURL }
    }

    init(customFeedOrigin: URL?) {
        self.customFeedOrigin = customFeedOrigin
    }

    func urlSession(
        _ session: URLSession,
        task: URLSessionTask,
        willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest,
        completionHandler: @escaping @Sendable (URLRequest?) -> Void
    ) {
        guard let url = request.url,
              AppUpdateManifestVerifier.isAllowedURL(url, customFeedOrigin: customFeedOrigin) else {
            lock.withLock { _rejectedURL = request.url?.absoluteString ?? "" }
            completionHandler(nil)
            return
        }
        completionHandler(request)
    }
}

public struct AppUpdateClient: Sendable {
    public let trustedPublicKeys: [String: String]
    public let sessionConfigurationFactory: @Sendable (_ feedURL: URL, _ network: VMNetworkConfiguration?) -> URLSessionConfiguration

    public init(
        trustedPublicKeys: [String: String] = AppUpdateManifestVerifier.defaultTrustedPublicKeys,
        sessionConfigurationFactory: @escaping @Sendable (_ feedURL: URL, _ network: VMNetworkConfiguration?) -> URLSessionConfiguration = AppUpdateClient.makeSessionConfiguration
    ) {
        self.trustedPublicKeys = trustedPublicKeys
        self.sessionConfigurationFactory = sessionConfigurationFactory
    }

    /// Resolves the update feed URL, honoring `BRINEWELL_UPDATE_FEED_URL` only when explicitly configured.
    public static func resolveFeedURL(
        environment: [String: String] = ProcessInfo.processInfo.environment
    ) throws -> (feedURL: URL, customOrigin: URL?) {
        guard let override = environment["BRINEWELL_UPDATE_FEED_URL"]?
            .trimmingCharacters(in: .whitespacesAndNewlines),
              !override.isEmpty else {
            return (AppUpdateManifestVerifier.defaultFeedURL, nil)
        }
        guard let url = URL(string: override),
              AppUpdateManifestVerifier.isAllowedURL(url, customFeedOrigin: url) else {
            throw AppUpdateClientError.invalidFeedURL(override)
        }
        return (url, url)
    }

    /// Creates an isolated URLSession configuration that follows macOS system proxy settings
    /// by default, and reuses Brinewell's configured network proxy when enabled (skipping loopback feeds).
    public static func makeSessionConfiguration(
        for feedURL: URL,
        network: VMNetworkConfiguration?
    ) -> URLSessionConfiguration {
        let config = URLSessionConfiguration.ephemeral
        config.urlCache = nil
        config.httpCookieStorage = nil
        config.httpShouldSetCookies = false
        config.urlCredentialStorage = nil
        config.timeoutIntervalForRequest = 30
        config.timeoutIntervalForResource = 60 * 60

        if let host = feedURL.host, AppUpdateManifestVerifier.isLoopbackHost(host) {
            return config
        }
        if let network, network.proxyEnabled, let proxy = makeProxyConfiguration(from: network) {
            config.proxyConfigurations = [proxy]
        }
        return config
    }

    static func makeProxyConfiguration(from network: VMNetworkConfiguration) -> ProxyConfiguration? {
        guard network.proxyEnabled, (try? network.validate()) != nil,
              let components = URLComponents(string: network.proxyURL),
              let scheme = components.scheme?.lowercased(),
              let host = components.host, !host.isEmpty,
              let portInt = components.port, let port = NWEndpoint.Port(rawValue: UInt16(portInt)) else {
            return nil
        }
        let endpoint = NWEndpoint.hostPort(host: NWEndpoint.Host(host), port: port)
        var proxy: ProxyConfiguration
        switch scheme {
        case "socks5":
            proxy = ProxyConfiguration(socksv5Proxy: endpoint)
        case "https":
            proxy = ProxyConfiguration(httpCONNECTProxy: endpoint, tlsOptions: .init())
        case "http":
            proxy = ProxyConfiguration(httpCONNECTProxy: endpoint)
        default:
            return nil
        }
        if let user = components.user, !user.isEmpty {
            proxy.applyCredential(username: user, password: components.password ?? "")
        }
        return proxy
    }

    public func fetchManifest(
        feedURL: URL = AppUpdateManifestVerifier.defaultFeedURL,
        customFeedOrigin: URL? = nil,
        currentVersion: AppVersion? = nil,
        network: VMNetworkConfiguration? = nil
    ) async throws -> AppUpdateManifest {
        guard AppUpdateManifestVerifier.isAllowedURL(feedURL, customFeedOrigin: customFeedOrigin) else {
            throw AppUpdateManifestError.disallowedURL(feedURL.absoluteString)
        }
        let config = sessionConfigurationFactory(feedURL, network)
        config.timeoutIntervalForRequest = 20
        config.timeoutIntervalForResource = 30
        let delegate = AllowedRedirectDelegate(customFeedOrigin: customFeedOrigin)
        let session = URLSession(configuration: config, delegate: delegate, delegateQueue: nil)
        defer { session.finishTasksAndInvalidate() }

        var request = URLRequest(url: feedURL)
        request.cachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        request.setValue("no-cache", forHTTPHeaderField: "Cache-Control")
        let userAgent = currentVersion.map { "Brinewell/\($0.shortVersionString)" } ?? "Brinewell"
        request.setValue(userAgent, forHTTPHeaderField: "User-Agent")

        let (data, response) = try await session.data(for: request)
        if let rejected = delegate.rejectedURL {
            throw AppUpdateManifestError.disallowedURL(rejected)
        }
        guard let http = response as? HTTPURLResponse else {
            throw AppUpdateClientError.unexpectedResponse
        }
        guard http.statusCode == 200 else {
            throw AppUpdateClientError.httpError(http.statusCode)
        }
        guard data.count <= AppUpdateManifestVerifier.maximumManifestBytes else {
            throw AppUpdateClientError.manifestTooLarge
        }
        let verifier = AppUpdateManifestVerifier(
            trustedPublicKeys: trustedPublicKeys,
            customFeedOrigin: customFeedOrigin
        )
        return try verifier.verifyAndDecode(data)
    }

    public func checkForUpdates(
        currentVersion: AppVersion,
        currentOS: OSVersionRequirement = .current(),
        feedURL: URL = AppUpdateManifestVerifier.defaultFeedURL,
        customFeedOrigin: URL? = nil,
        network: VMNetworkConfiguration? = nil
    ) async throws -> AppUpdateCheckResult {
        let manifest = try await fetchManifest(
            feedURL: feedURL,
            customFeedOrigin: customFeedOrigin,
            currentVersion: currentVersion,
            network: network
        )
        guard let remoteVersion = manifest.appVersion, let requiredOS = manifest.minimumOSRequirement else {
            throw AppUpdateManifestError.invalidManifest("missing version metadata")
        }
        guard remoteVersion > currentVersion else {
            return .upToDate(current: currentVersion, latest: manifest)
        }
        guard requiredOS.isSatisfied(by: currentOS) else {
            return .unsupportedOS(current: currentVersion, manifest: manifest, requiredOS: requiredOS)
        }
        return .updateAvailable(current: currentVersion, manifest: manifest)
    }

    /// Downloads the update DMG with HTTP Range resume support and verifies exact size & SHA-256.
    public func downloadAsset(
        for manifest: AppUpdateManifest,
        to destinationURL: URL,
        customFeedOrigin: URL? = nil,
        network: VMNetworkConfiguration? = nil,
        progress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws -> URL {
        guard let assetURL = manifest.assetURL,
              AppUpdateManifestVerifier.isAllowedURL(assetURL, customFeedOrigin: customFeedOrigin) else {
            throw AppUpdateManifestError.disallowedURL(manifest.asset.url)
        }
        let expectedSize = manifest.asset.size
        let expectedSHA256 = manifest.asset.normalizedSHA256
        let sidecarURL = destinationURL.appendingPathExtension("meta.json")

        // Reuse an already-downloaded verified DMG immediately.
        if let attrs = try? FileManager.default.attributesOfItem(atPath: destinationURL.path),
           let existingSize = (attrs[.size] as? NSNumber)?.int64Value,
           existingSize == expectedSize,
           (try? Self.sha256Hex(ofFileAt: destinationURL)) == expectedSHA256 {
            progress(expectedSize, expectedSize)
            return destinationURL
        }

        let config = sessionConfigurationFactory(assetURL, network)
        let downloader = ResumableUpdateDownloader(
            assetURL: assetURL,
            expectedSize: expectedSize,
            expectedSHA256: expectedSHA256,
            customFeedOrigin: customFeedOrigin,
            sessionConfiguration: config
        )
        return try await downloader.download(to: destinationURL, sidecarURL: sidecarURL, progress: progress)
    }

    public static func sha256Hex(ofFileAt url: URL) throws -> String {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        var hasher = SHA256()
        while true {
            let chunk = try handle.read(upToCount: 64 * 1024)
            guard let chunk, !chunk.isEmpty else { break }
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}

private final class ResumableUpdateDownloader: NSObject, URLSessionDataDelegate, @unchecked Sendable {
    private struct Metadata: Codable, Equatable {
        let url: String
        let size: Int64
        let sha256: String
        let etag: String?
        let lastModified: String?

        var validator: String? {
            if let etag, !etag.isEmpty, !etag.hasPrefix("W/") { return etag }
            if let lastModified, !lastModified.isEmpty { return lastModified }
            return nil
        }

        func matches(url: String, size: Int64, sha256: String) -> Bool {
            self.url == url && self.size == size && self.sha256 == sha256
        }
    }

    private struct Transfer {
        let destinationURL: URL
        let sidecarURL: URL
        let file: FileHandle
        let progress: @Sendable (Int64, Int64) -> Void
        let continuation: CheckedContinuation<URL, Error>
        var received: Int64
        var responseAccepted = false
        var failure: Error?
        var lastUpdate = Date.distantPast
    }

    private let assetURL: URL
    private let expectedSize: Int64
    private let expectedSHA256: String
    private let customFeedOrigin: URL?
    private let lock = NSLock()
    private var session: URLSession!
    private var task: URLSessionDataTask?
    private var transfer: Transfer?
    private var cancelled = false

    init(
        assetURL: URL,
        expectedSize: Int64,
        expectedSHA256: String,
        customFeedOrigin: URL?,
        sessionConfiguration: URLSessionConfiguration
    ) {
        self.assetURL = assetURL
        self.expectedSize = expectedSize
        self.expectedSHA256 = expectedSHA256
        self.customFeedOrigin = customFeedOrigin
        super.init()
        let queue = OperationQueue()
        queue.maxConcurrentOperationCount = 1
        session = URLSession(configuration: sessionConfiguration, delegate: self, delegateQueue: queue)
    }

    func download(
        to destinationURL: URL,
        sidecarURL: URL,
        progress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws -> URL {
        defer { session.finishTasksAndInvalidate() }
        try Task.checkCancellation()
        try FileManager.default.createDirectory(
            at: destinationURL.deletingLastPathComponent(),
            withIntermediateDirectories: true,
            attributes: [.posixPermissions: 0o700]
        )

        let existingAttrs = try? FileManager.default.attributesOfItem(atPath: destinationURL.path)
        let existingSize = (existingAttrs?[.size] as? NSNumber)?.int64Value ?? 0
        let previousMeta = (try? Data(contentsOf: sidecarURL))
            .flatMap { try? JSONDecoder().decode(Metadata.self, from: $0) }
        let canResume = previousMeta.map {
            $0.matches(url: assetURL.absoluteString, size: expectedSize, sha256: expectedSHA256)
                && existingSize > 0 && existingSize < expectedSize
        } == true

        let fd = open(destinationURL.path, O_RDWR | O_CREAT | O_NOFOLLOW, 0o600)
        guard fd >= 0 else {
            throw AppUpdateClientError.fileWriteFailed(String(cString: strerror(errno)))
        }
        let file = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        let resumeOffset: Int64 = canResume ? existingSize : 0
        do {
            if resumeOffset == 0 {
                try file.truncate(atOffset: 0)
            }
            try file.seek(toOffset: UInt64(resumeOffset))
        } catch {
            try? file.close()
            throw AppUpdateClientError.fileWriteFailed(error.localizedDescription)
        }

        var request = URLRequest(url: assetURL)
        request.cachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        request.setValue("identity", forHTTPHeaderField: "Accept-Encoding")
        if resumeOffset > 0 {
            request.setValue("bytes=\(resumeOffset)-", forHTTPHeaderField: "Range")
            if let validator = previousMeta?.validator {
                request.setValue(validator, forHTTPHeaderField: "If-Range")
            }
        }
        let downloadRequest = request

        let downloadedURL: URL = try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<URL, Error>) in
                lock.withLock {
                    if cancelled || Task.isCancelled {
                        try? file.close()
                        continuation.resume(throwing: CancellationError())
                        return
                    }
                    transfer = Transfer(
                        destinationURL: destinationURL,
                        sidecarURL: sidecarURL,
                        file: file,
                        progress: progress,
                        continuation: continuation,
                        received: resumeOffset
                    )
                    let dataTask = session.dataTask(with: downloadRequest)
                    task = dataTask
                    dataTask.resume()
                }
            }
        } onCancel: {
            self.cancel()
        }

        try Task.checkCancellation()
        let actualSHA = try AppUpdateClient.sha256Hex(ofFileAt: downloadedURL)
        guard actualSHA == expectedSHA256 else {
            try? FileManager.default.removeItem(at: downloadedURL)
            try? FileManager.default.removeItem(at: sidecarURL)
            throw AppUpdateClientError.checksumMismatch
        }
        return downloadedURL
    }

    func cancel() {
        lock.withLock {
            cancelled = true
            task?.cancel()
        }
    }

    func urlSession(
        _ session: URLSession,
        task: URLSessionTask,
        willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest,
        completionHandler: @escaping (URLRequest?) -> Void
    ) {
        guard let url = request.url,
              AppUpdateManifestVerifier.isAllowedURL(url, customFeedOrigin: customFeedOrigin) else {
            lock.withLock {
                if var active = transfer, active.failure == nil {
                    active.failure = AppUpdateManifestError.disallowedURL(request.url?.absoluteString ?? "")
                    transfer = active
                }
            }
            completionHandler(nil)
            return
        }
        completionHandler(request)
    }

    func urlSession(
        _ session: URLSession,
        dataTask: URLSessionDataTask,
        didReceive response: URLResponse,
        completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
    ) {
        let accepted = lock.withLock { () -> Transfer? in
            guard var active = transfer, let http = response as? HTTPURLResponse else { return nil }
            do {
                if let encoding = http.value(forHTTPHeaderField: "Content-Encoding")?.lowercased(),
                   !encoding.isEmpty, encoding != "identity" {
                    throw AppUpdateClientError.unexpectedResponse
                }
                if http.statusCode == 200 {
                    if response.expectedContentLength > 0 && response.expectedContentLength != expectedSize {
                        throw AppUpdateClientError.unexpectedResponse
                    }
                    if active.received > 0 {
                        try active.file.truncate(atOffset: 0)
                        try active.file.seek(toOffset: 0)
                        active.received = 0
                    }
                } else if http.statusCode == 206, active.received > 0 {
                    let expectedRange = "bytes \(active.received)-\(expectedSize - 1)/\(expectedSize)"
                    guard http.value(forHTTPHeaderField: "Content-Range") == expectedRange else {
                        throw AppUpdateClientError.unexpectedResponse
                    }
                    if response.expectedContentLength > 0 &&
                        response.expectedContentLength != expectedSize - active.received {
                        throw AppUpdateClientError.unexpectedResponse
                    }
                } else {
                    throw AppUpdateClientError.httpError(http.statusCode)
                }

                let meta = Metadata(
                    url: assetURL.absoluteString,
                    size: expectedSize,
                    sha256: expectedSHA256,
                    etag: http.value(forHTTPHeaderField: "ETag"),
                    lastModified: http.value(forHTTPHeaderField: "Last-Modified")
                )
                try? JSONEncoder().encode(meta).write(to: active.sidecarURL, options: .atomic)

                active.responseAccepted = true
                transfer = active
                return active
            } catch {
                active.failure = error
                transfer = active
                return nil
            }
        }
        if let active = accepted {
            active.progress(active.received, expectedSize)
        }
        completionHandler(accepted != nil ? .allow : .cancel)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        let update = lock.withLock { () -> (Transfer?, Bool) in
            guard var active = transfer, active.responseAccepted, active.failure == nil else {
                return (nil, false)
            }
            var reportProgress = false
            do {
                guard Int64(data.count) <= expectedSize - active.received else {
                    throw AppUpdateClientError.unexpectedResponse
                }
                try active.file.write(contentsOf: data)
                active.received += Int64(data.count)
                if Date().timeIntervalSince(active.lastUpdate) >= 0.15 {
                    reportProgress = true
                    active.lastUpdate = Date()
                }
            } catch {
                active.failure = error
            }
            transfer = active
            return (reportProgress ? active : nil, active.failure != nil)
        }
        if let active = update.0 {
            active.progress(active.received, expectedSize)
        }
        if update.1 {
            dataTask.cancel()
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        let completed = lock.withLock { () -> (Transfer, Bool)? in
            guard let active = transfer else { return nil }
            transfer = nil
            self.task = nil
            return (active, cancelled)
        }
        guard let (active, wasCancelled) = completed else { return }
        do {
            try active.file.synchronize()
            try active.file.close()
            if wasCancelled { throw CancellationError() }
            if let failure = active.failure { throw failure }
            if let error { throw error }
            guard active.responseAccepted, active.received == expectedSize else {
                throw AppUpdateClientError.downloadIncomplete
            }
            active.progress(active.received, expectedSize)
            active.continuation.resume(returning: active.destinationURL)
        } catch {
            try? active.file.close()
            active.continuation.resume(throwing: error)
        }
    }
}
