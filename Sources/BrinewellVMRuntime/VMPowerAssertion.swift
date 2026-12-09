import Foundation
import IOKit.pwr_mgt

/// Opaque token from ProcessInfo.beginActivity, retained until endActivity.
typealias VMActivityToken = NSObjectProtocol

/// What VMPowerAssertion calls to hold a power assertion. The default backend wraps
/// ProcessInfo; tests inject a recorder so assertions can be checked without the host.
protocol VMActivityBackend {
    func beginActivity(options: ProcessInfo.ActivityOptions, reason: String) -> any VMActivityToken
    func endActivity(token: any VMActivityToken)
}

/// Pairs a ProcessInfo activity token with an IOKit `PreventSystemSleep` assertion.
///
/// `ProcessInfo.beginActivity(.idleSystemSleepDisabled)` only creates
/// `PreventUserIdleSystemSleep`, which powerd ignores during DarkWake (display
/// asleep / console locked): the machine still cycles Maintenance Sleep
/// (~15s sleep / ~45s DarkWake), pausing the VM and dropping the network link.
/// `kIOPMAssertionTypePreventSystemSleep` — the unprivileged assertion
/// `caffeinate -s` uses — is honoured in DarkWake on AC power, and Apple
/// ignores it on battery, so holding it alongside the ProcessInfo activity is
/// safe and keeps the VM (and its SSH link) awake on locked headless hosts.
private final class CombinedActivityToken: NSObject {
    let activity: NSObjectProtocol
    var systemSleepAssertionID: IOPMAssertionID

    init(activity: NSObjectProtocol, systemSleepAssertionID: IOPMAssertionID) {
        self.activity = activity
        self.systemSleepAssertionID = systemSleepAssertionID
    }

    deinit {
        if systemSleepAssertionID != IOPMAssertionID(kIOPMNullAssertionID) {
            IOPMAssertionRelease(systemSleepAssertionID)
            systemSleepAssertionID = IOPMAssertionID(kIOPMNullAssertionID)
        }
    }
}

struct ProcessInfoActivityBackend: VMActivityBackend {
    func beginActivity(options: ProcessInfo.ActivityOptions, reason: String) -> any VMActivityToken {
        let activity = ProcessInfo.processInfo.beginActivity(options: options, reason: reason)
        guard options.contains(.idleSystemSleepDisabled) else { return activity }
        var assertionID = IOPMAssertionID(kIOPMNullAssertionID)
        let result = IOPMAssertionCreateWithName(
            kIOPMAssertionTypePreventSystemSleep as CFString,
            IOPMAssertionLevel(kIOPMAssertionLevelOn),
            reason as CFString,
            &assertionID
        )
        if result != kIOReturnSuccess {
            assertionID = IOPMAssertionID(kIOPMNullAssertionID)
        }
        return CombinedActivityToken(activity: activity, systemSleepAssertionID: assertionID)
    }

    func endActivity(token: any VMActivityToken) {
        if let combined = token as? CombinedActivityToken {
            if combined.systemSleepAssertionID != IOPMAssertionID(kIOPMNullAssertionID) {
                IOPMAssertionRelease(combined.systemSleepAssertionID)
                combined.systemSleepAssertionID = IOPMAssertionID(kIOPMNullAssertionID)
            }
            ProcessInfo.processInfo.endActivity(combined.activity)
        } else {
            ProcessInfo.processInfo.endActivity(token)
        }
    }
}

/// The host power assertions a Brinewell VM session needs (M4-BUG-01, M4-BUG-06).
///
/// Without an assertion App Nap throttles the VM process and a `pmset sleep=1` host
/// sleeps with the session open. The running assertion holds both off for as long as
/// the VM runs. The display assertion (.idleDisplaySleepDisabled) is held only while
/// the VM runs and a session signal is active: fullscreen, a connected physical
/// gamepad, or a focused game frame.
///
/// Lock-protected so Runtime's MainActor calls and its nonisolated deinit agree;
/// every begin is matched by exactly one end, and nothing is ever ended twice.
// @unchecked Sendable: every field is guarded by `lock`, so sharing the controller between
// the MainActor and a nonisolated deinit is safe.
final class VMPowerAssertion: @unchecked Sendable {
    static let runningOptions: ProcessInfo.ActivityOptions = [
        .userInitiated, .idleSystemSleepDisabled, .latencyCritical,
    ]
    static let runningReason = "Brinewell virtual machine running"
    static let displayOptions: ProcessInfo.ActivityOptions = [
        .idleDisplaySleepDisabled, .userInitiated,
    ]
    static let displayReason = "Brinewell active fullscreen or game session"

    private let backend: VMActivityBackend
    private let lock = NSLock()
    private var running = false
    private var fullscreen = false
    private var gamepadActive = false
    private var gameActive = false
    private var runningToken: (any VMActivityToken)?
    private var displayToken: (any VMActivityToken)?

    init(backend: VMActivityBackend = ProcessInfoActivityBackend()) {
        self.backend = backend
    }

    func setVMRunning(_ value: Bool) {
        lock.lock()
        defer { lock.unlock() }
        running = value
        recomputeLocked()
    }

    func setFullScreen(_ value: Bool) {
        lock.lock()
        defer { lock.unlock() }
        fullscreen = value
        recomputeLocked()
    }

    func setGamepadActive(_ value: Bool) {
        lock.lock()
        defer { lock.unlock() }
        gamepadActive = value
        recomputeLocked()
    }

    func setGameActive(_ value: Bool) {
        lock.lock()
        defer { lock.unlock() }
        gameActive = value
        recomputeLocked()
    }

    /// Ends every held assertion; safe to call repeatedly and from deinit.
    func releaseAll() {
        lock.lock()
        defer { lock.unlock() }
        running = false
        fullscreen = false
        gamepadActive = false
        gameActive = false
        recomputeLocked()
    }

    var isRunningAssertionHeld: Bool {
        lock.lock()
        defer { lock.unlock() }
        return runningToken != nil
    }

    var isDisplayAssertionHeld: Bool {
        lock.lock()
        defer { lock.unlock() }
        return displayToken != nil
    }

    deinit {
        releaseAll()
    }

    private func recomputeLocked() {
        if running {
            if runningToken == nil {
                runningToken = backend.beginActivity(options: Self.runningOptions, reason: Self.runningReason)
            }
        } else if let token = runningToken {
            runningToken = nil
            backend.endActivity(token: token)
        }
        let wantsDisplay = running && (fullscreen || gamepadActive || gameActive)
        if wantsDisplay {
            if displayToken == nil {
                displayToken = backend.beginActivity(options: Self.displayOptions, reason: Self.displayReason)
            }
        } else if let token = displayToken {
            displayToken = nil
            backend.endActivity(token: token)
        }
    }
}