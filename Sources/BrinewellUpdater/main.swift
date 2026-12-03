import BrinewellCore
import Darwin
import Foundation

private struct UpdaterArguments {
    let parentPID: pid_t
    let targetPath: String
    let stagedPath: String
    let expectedVersion: String?
    let expectedBuild: Int?
    let resultFilePath: String?
    let cleanupDMGPath: String?
    let cleanupSelfDirPath: String?
    let relaunch: Bool
    let registerLaunchServices: Bool
    let timeoutSeconds: Int

    static func parse(_ rawArgs: [String]) throws -> UpdaterArguments {
        var parentPID: pid_t?
        var targetPath: String?
        var stagedPath: String?
        var expectedVersion: String?
        var expectedBuild: Int?
        var resultFilePath: String?
        var cleanupDMGPath: String?
        var cleanupSelfDirPath: String?
        var relaunch = false
        var registerLaunchServices = true
        var timeoutSeconds = 30

        var index = 0
        while index < rawArgs.count {
            let arg = rawArgs[index]
            func nextValue() throws -> String {
                index += 1
                guard index < rawArgs.count else {
                    throw UpdaterFailure("Missing value for argument \(arg)")
                }
                return rawArgs[index]
            }
            switch arg {
            case "--parent-pid":
                let raw = try nextValue()
                guard let parsed = Int32(raw), parsed >= 0 else {
                    throw UpdaterFailure("Invalid --parent-pid: \(raw)")
                }
                parentPID = parsed
            case "--target":
                targetPath = try nextValue()
            case "--staged":
                stagedPath = try nextValue()
            case "--expected-version":
                expectedVersion = try nextValue()
            case "--expected-build":
                let raw = try nextValue()
                guard let parsed = Int(raw), parsed > 0 else {
                    throw UpdaterFailure("Invalid --expected-build: \(raw)")
                }
                expectedBuild = parsed
            case "--result-file":
                resultFilePath = try nextValue()
            case "--cleanup-dmg":
                cleanupDMGPath = try nextValue()
            case "--cleanup-self-dir":
                cleanupSelfDirPath = try nextValue()
            case "--relaunch":
                relaunch = true
            case "--no-lsregister":
                registerLaunchServices = false
            case "--timeout":
                let raw = try nextValue()
                guard let parsed = Int(raw), parsed > 0, parsed <= 300 else {
                    throw UpdaterFailure("Invalid --timeout: \(raw)")
                }
                timeoutSeconds = parsed
            default:
                throw UpdaterFailure("Unknown argument: \(arg)")
            }
            index += 1
        }

        guard let targetPath, targetPath.hasPrefix("/"),
              let stagedPath, stagedPath.hasPrefix("/") else {
            throw UpdaterFailure("Both --target and --staged must be absolute paths.")
        }
        return UpdaterArguments(
            parentPID: parentPID ?? 0,
            targetPath: targetPath,
            stagedPath: stagedPath,
            expectedVersion: expectedVersion,
            expectedBuild: expectedBuild,
            resultFilePath: resultFilePath,
            cleanupDMGPath: cleanupDMGPath,
            cleanupSelfDirPath: cleanupSelfDirPath,
            relaunch: relaunch,
            registerLaunchServices: registerLaunchServices,
            timeoutSeconds: timeoutSeconds
        )
    }
}

private struct UpdaterFailure: Error, CustomStringConvertible {
    let message: String
    init(_ message: String) { self.message = message }
    var description: String { message }
}

private func logLine(_ message: String) {
    let line = "[brinewell-updater] \(message)\n"
    FileHandle.standardError.write(Data(line.utf8))
}

private func isProcessAlive(_ pid: pid_t) -> Bool {
    guard pid > 0 else { return false }
    if kill(pid, 0) == 0 { return true }
    return errno == EPERM
}

/// Waits for `pid` to exit using kqueue `EVFILT_PROC` (`NOTE_EXIT`), falling back to a brief
/// bounded check only if kqueue cannot attach.
private func waitForParentExit(pid: pid_t, timeoutSeconds: Int) -> Bool {
    guard pid > 0 else { return true }
    guard isProcessAlive(pid) else { return true }

    let deadline = Date().addingTimeInterval(TimeInterval(timeoutSeconds))
    let kq = kqueue()
    if kq >= 0 {
        defer { close(kq) }
        var change = kevent(
            ident: UInt(pid),
            filter: Int16(EVFILT_PROC),
            flags: UInt16(EV_ADD | EV_ONESHOT),
            fflags: UInt32(NOTE_EXIT),
            data: 0,
            udata: nil
        )
        let registered = kevent(kq, &change, 1, nil, 0, nil)
        if registered == -1 {
            if errno == ESRCH { return true }
        } else {
            var event = kevent()
            while true {
                let remaining = deadline.timeIntervalSinceNow
                if remaining <= 0 {
                    return !isProcessAlive(pid)
                }
                var ts = timespec(
                    tv_sec: Int(remaining),
                    tv_nsec: Int((remaining - floor(remaining)) * 1_000_000_000)
                )
                let count = kevent(kq, nil, 0, &event, 1, &ts)
                if count > 0 {
                    return true
                }
                if count == 0 {
                    return !isProcessAlive(pid)
                }
                if errno == EINTR {
                    continue
                }
                break
            }
        }
    }

    while Date() < deadline {
        if !isProcessAlive(pid) { return true }
        usleep(50_000)
    }
    return !isProcessAlive(pid)
}

private func realDirectoryStat(at path: String) throws -> stat {
    var info = stat()
    guard lstat(path, &info) == 0 else {
        throw UpdaterFailure("Path does not exist (\(path)): \(String(cString: strerror(errno)))")
    }
    guard (info.st_mode & S_IFMT) == S_IFDIR else {
        throw UpdaterFailure("Path is not a real directory: \(path)")
    }
    return info
}

private func validateStagedBundle(at path: String, expectedVersion: String?, expectedBuild: Int?) throws -> (version: String, build: Int) {
    let plistURL = URL(fileURLWithPath: path).appendingPathComponent("Contents/Info.plist")
    guard let data = try? Data(contentsOf: plistURL),
          let plist = try? PropertyListSerialization.propertyList(from: data, format: nil) as? [String: Any] else {
        throw UpdaterFailure("Staged bundle is missing a readable Info.plist.")
    }
    guard (plist["CFBundleIdentifier"] as? String) == AppUpdateStager.expectedBundleIdentifier else {
        throw UpdaterFailure("Staged bundle has unexpected CFBundleIdentifier.")
    }
    guard let short = plist["CFBundleShortVersionString"] as? String,
          let buildStr = plist["CFBundleVersion"] as? String,
          let parsed = AppVersion.parse(shortVersion: short, build: buildStr),
          parsed.build > 0 else {
        throw UpdaterFailure("Staged bundle has invalid version metadata.")
    }
    if let expectedVersion, let expectedBuild {
        guard let expected = AppVersion.parse(shortVersion: expectedVersion, build: String(expectedBuild)),
              parsed == expected else {
            throw UpdaterFailure("Staged bundle version \(parsed.displayString) does not match expected \(expectedVersion) (\(expectedBuild)).")
        }
    }
    return (parsed.shortVersionString, parsed.build)
}

private func performAtomicSwap(stagedPath: String, targetPath: String) throws -> String {
    if renameatx_np(AT_FDCWD, stagedPath, AT_FDCWD, targetPath, UInt32(RENAME_SWAP)) == 0 {
        return stagedPath
    }
    let swapErr = errno
    guard swapErr == ENOTSUP || swapErr == EINVAL else {
        throw UpdaterFailure("Atomic swap failed: \(String(cString: strerror(swapErr)))")
    }

    // Fallback for filesystems without RENAME_SWAP: rename target -> backup, staged -> target,
    // restoring backup immediately on error so target is never lost.
    let parent = URL(fileURLWithPath: targetPath).deletingLastPathComponent()
    let backupPath = parent.appendingPathComponent(".Brinewell.rollback-\(UUID().uuidString).app").path
    guard rename(targetPath, backupPath) == 0 else {
        throw UpdaterFailure("Could not move existing bundle aside: \(String(cString: strerror(errno)))")
    }
    if rename(stagedPath, targetPath) != 0 {
        let moveErr = errno
        _ = rename(backupPath, targetPath)
        throw UpdaterFailure("Could not place new bundle: \(String(cString: strerror(moveErr)))")
    }
    return backupPath
}

private func runUtility(_ path: String, arguments: [String]) -> Int32 {
    let process = Process()
    process.executableURL = URL(fileURLWithPath: path)
    process.arguments = arguments
    process.standardInput = FileHandle.nullDevice
    do {
        try process.run()
        process.waitUntilExit()
        return process.terminationStatus
    } catch {
        logLine("failed to run \(path): \(error.localizedDescription)")
        return -1
    }
}

private func writeResult(_ result: AppUpdateInstallResult, to path: String?) {
    guard let path, !path.isEmpty else { return }
    do {
        try result.write(to: URL(fileURLWithPath: path))
    } catch {
        logLine("failed to write result file: \(error.localizedDescription)")
    }
}

private func cleanupSelfDirectory(_ path: String?) {
    guard let path, !path.isEmpty else { return }
    let url = URL(fileURLWithPath: path).standardizedFileURL
    let name = url.lastPathComponent
    guard name.hasPrefix("runner-") || name.hasPrefix("brinewell-updater-") else { return }
    try? FileManager.default.removeItem(at: url)
}

private func run() -> Int32 {
    let args: UpdaterArguments
    do {
        args = try UpdaterArguments.parse(Array(CommandLine.arguments.dropFirst()))
    } catch {
        logLine("\(error)")
        return 2
    }

    defer { cleanupSelfDirectory(args.cleanupSelfDirPath) }

    let fallbackVersion = args.expectedVersion ?? ""
    let fallbackBuild = args.expectedBuild ?? 0

    func failAndRecover(_ message: String, relaunchExisting: Bool) -> Int32 {
        logLine("error: \(message)")
        try? FileManager.default.removeItem(atPath: args.stagedPath)
        writeResult(
            AppUpdateInstallResult(
                status: .failed,
                targetVersion: fallbackVersion,
                targetBuild: fallbackBuild,
                message: message
            ),
            to: args.resultFilePath
        )
        if relaunchExisting && args.relaunch {
            _ = runUtility("/usr/bin/open", arguments: ["-n", args.targetPath])
        }
        return 1
    }

    guard waitForParentExit(pid: args.parentPID, timeoutSeconds: args.timeoutSeconds) else {
        return failAndRecover(
            "Timed out waiting for Brinewell (PID \(args.parentPID)) to quit.",
            relaunchExisting: false
        )
    }

    let resolvedVersion: (version: String, build: Int)
    do {
        let targetStat = try realDirectoryStat(at: args.targetPath)
        let stagedStat = try realDirectoryStat(at: args.stagedPath)
        guard targetStat.st_dev == stagedStat.st_dev else {
            throw UpdaterFailure("Staged bundle and target bundle are on different volumes.")
        }
        resolvedVersion = try validateStagedBundle(
            at: args.stagedPath,
            expectedVersion: args.expectedVersion,
            expectedBuild: args.expectedBuild
        )
    } catch {
        return failAndRecover("\(error)", relaunchExisting: true)
    }

    let oldBundleToDelete: String
    do {
        oldBundleToDelete = try performAtomicSwap(stagedPath: args.stagedPath, targetPath: args.targetPath)
    } catch {
        return failAndRecover("\(error)", relaunchExisting: true)
    }

    // Immediately remove the replaced bundle so no backup copy remains on disk.
    do {
        try FileManager.default.removeItem(atPath: oldBundleToDelete)
    } catch {
        logLine("warning: could not remove replaced bundle at \(oldBundleToDelete): \(error.localizedDescription)")
    }

    if let dmgPath = args.cleanupDMGPath, !dmgPath.isEmpty {
        try? FileManager.default.removeItem(atPath: dmgPath)
        try? FileManager.default.removeItem(atPath: dmgPath + ".meta.json")
    }

    // Refresh outer bundle mtime and LaunchServices registration so macOS picks up
    // the new Info.plist and Game Mode metadata immediately.
    _ = utimes(args.targetPath, nil)
    if args.registerLaunchServices {
        let lsregister = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
        if FileManager.default.isExecutableFile(atPath: lsregister) {
            let status = runUtility(lsregister, arguments: ["-f", args.targetPath])
            if status != 0 {
                logLine("warning: lsregister exited with status \(status)")
            }
        }
    }

    writeResult(
        AppUpdateInstallResult(
            status: .succeeded,
            targetVersion: resolvedVersion.version,
            targetBuild: resolvedVersion.build
        ),
        to: args.resultFilePath
    )

    if args.relaunch {
        let status = runUtility("/usr/bin/open", arguments: ["-n", args.targetPath])
        if status != 0 {
            logLine("warning: open -n exited with status \(status)")
            return 1
        }
    }

    logLine("updated \(args.targetPath) to \(resolvedVersion.version) (\(resolvedVersion.build))")
    return 0
}

exit(run())
