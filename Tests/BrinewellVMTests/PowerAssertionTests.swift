import XCTest
@testable import BrinewellVMRuntime

private final class FakeToken: NSObject {
    let id: Int
    init(id: Int) { self.id = id }
}

private final class RecordingBackend: VMActivityBackend {
    struct Begin {
        let options: ProcessInfo.ActivityOptions
        let reason: String
    }

    private(set) var begins: [Begin] = []
    private(set) var endedIDs: [Int] = []
    private var counter = 0

    func beginActivity(options: ProcessInfo.ActivityOptions, reason: String) -> any VMActivityToken {
        begins.append(Begin(options: options, reason: reason))
        counter += 1
        return FakeToken(id: counter)
    }

    func endActivity(token: any VMActivityToken) {
        endedIDs.append((token as? FakeToken)?.id ?? -1)
    }
}

final class PowerAssertionTests: XCTestCase {
    private func makeController() -> (VMPowerAssertion, RecordingBackend) {
        let backend = RecordingBackend()
        return (VMPowerAssertion(backend: backend), backend)
    }

    func testRunningAssertionAcquireReleaseIsIdempotent() {
        let (power, backend) = makeController()
        power.setVMRunning(true)
        XCTAssertEqual(backend.begins.count, 1)
        XCTAssertEqual(backend.begins[0].options, VMPowerAssertion.runningOptions)
        XCTAssertEqual(backend.begins[0].reason, VMPowerAssertion.runningReason)
        XCTAssertTrue(power.isRunningAssertionHeld)

        power.setVMRunning(true)
        XCTAssertEqual(backend.begins.count, 1, "a repeated start must not acquire twice")

        power.setVMRunning(false)
        XCTAssertEqual(backend.endedIDs, [1], "the running token ends exactly once")
        XCTAssertFalse(power.isRunningAssertionHeld)

        power.setVMRunning(false)
        XCTAssertEqual(backend.endedIDs, [1], "a repeated stop must not end twice")
    }

    func testStartFailureReleasesTheRunningAssertion() {
        let (power, backend) = makeController()
        power.setVMRunning(true)
        power.setVMRunning(false) // start() failed after acquiring
        power.setVMRunning(false)
        XCTAssertEqual(backend.begins.count, 1)
        XCTAssertEqual(backend.endedIDs, [1])
    }

    func testDisplayAssertionFollowsSessionSignals() {
        let (power, backend) = makeController()
        power.setVMRunning(true)
        XCTAssertEqual(backend.begins.count, 1, "no display assertion without a session signal")

        power.setFullScreen(true)
        XCTAssertEqual(backend.begins.count, 2)
        XCTAssertEqual(backend.begins[1].options, VMPowerAssertion.displayOptions)
        XCTAssertEqual(backend.begins[1].reason, VMPowerAssertion.displayReason)
        XCTAssertTrue(power.isDisplayAssertionHeld)
        power.setFullScreen(false)
        XCTAssertEqual(backend.endedIDs, [2], "the display token ends when its signal clears")
        XCTAssertFalse(power.isDisplayAssertionHeld)

        power.setGamepadActive(true)
        XCTAssertTrue(power.isDisplayAssertionHeld)
        power.setGamepadActive(false)
        XCTAssertFalse(power.isDisplayAssertionHeld)

        power.setGameActive(true)
        XCTAssertTrue(power.isDisplayAssertionHeld)
        power.setGameActive(false)
        XCTAssertFalse(power.isDisplayAssertionHeld)

        // All three at once: one display assertion, not three.
        let before = backend.begins.count
        power.setFullScreen(true)
        power.setGamepadActive(true)
        power.setGameActive(true)
        XCTAssertEqual(backend.begins.count, before + 1)
        power.setGameActive(false)
        XCTAssertTrue(power.isDisplayAssertionHeld, "another signal still holds the display")
        power.setGamepadActive(false)
        XCTAssertTrue(power.isDisplayAssertionHeld)
        power.setFullScreen(false)
        XCTAssertFalse(power.isDisplayAssertionHeld)
        XCTAssertEqual(backend.endedIDs.count, backend.begins.count - 1,
                       "every display begin is matched by one end; the running token is still held")
    }

    func testDisplayAssertionRequiresTheVMRunning() {
        let (power, backend) = makeController()
        power.setFullScreen(true)
        XCTAssertEqual(backend.begins.count, 0, "signals without a running VM assert nothing")

        power.setVMRunning(true)
        XCTAssertEqual(backend.begins.count, 2, "the latched fullscreen signal asserts at once")
        XCTAssertTrue(power.isDisplayAssertionHeld)

        power.setVMRunning(false)
        XCTAssertEqual(backend.endedIDs, [1, 2], "stopping the VM releases both assertions")
        XCTAssertFalse(power.isRunningAssertionHeld)
        XCTAssertFalse(power.isDisplayAssertionHeld)
    }

    func testReleaseAllIsIdempotent() {
        let (power, backend) = makeController()
        power.setVMRunning(true)
        power.setFullScreen(true)
        power.releaseAll()
        XCTAssertEqual(backend.endedIDs, [1, 2])
        XCTAssertFalse(power.isRunningAssertionHeld)
        XCTAssertFalse(power.isDisplayAssertionHeld)

        power.releaseAll()
        XCTAssertEqual(backend.endedIDs, [1, 2], "releaseAll never ends twice")
    }

    func testDeinitReleasesHeldAssertions() {
        let backend = RecordingBackend()
        do {
            let power = VMPowerAssertion(backend: backend)
            power.setVMRunning(true)
            power.setGameActive(true)
            XCTAssertTrue(power.isDisplayAssertionHeld)
        }
        XCTAssertEqual(backend.endedIDs.count, 2, "deinit ends both held assertions")
        XCTAssertEqual(Set(backend.endedIDs), Set([1, 2]))
    }

    func testRepeatedSameSignalsDoNotChurnAssertions() {
        let (power, backend) = makeController()
        power.setVMRunning(true)
        power.setGamepadActive(true)
        power.setGamepadActive(true)
        power.setGameActive(true)
        XCTAssertEqual(backend.begins.count, 2, "repeated identical signals keep one of each assertion")
        power.setGameActive(false)
        power.setGamepadActive(false)
        XCTAssertEqual(backend.endedIDs, [2], "the display assertion ends once, when the last signal clears")
        XCTAssertTrue(power.isRunningAssertionHeld)
        power.setVMRunning(false)
        XCTAssertEqual(backend.endedIDs, [2, 1])
    }

    func testProcessInfoBackendRoundTripsSystemSleepAssertion() {
        // M4-W4 DarkWake fix: running-style options (.idleSystemSleepDisabled) pair the
        // ProcessInfo activity with an IOKit PreventSystemSleep assertion so powerd keeps
        // an AC host awake during DarkWake / locked screens. begin+end must round-trip
        // cleanly, and dropping a token without endActivity must not crash
        // (CombinedActivityToken.deinit releases the IOKit assertion).
        let backend = ProcessInfoActivityBackend()
        let runningToken = backend.beginActivity(
            options: VMPowerAssertion.runningOptions, reason: "unit test running activity")
        backend.endActivity(token: runningToken)

        // Leak path: the token is released without endActivity; deinit must clean up.
        _ = backend.beginActivity(
            options: VMPowerAssertion.runningOptions, reason: "unit test leak path")

        // Display-style options (no .idleSystemSleepDisabled) use the plain ProcessInfo path.
        let displayToken = backend.beginActivity(
            options: VMPowerAssertion.displayOptions, reason: "unit test display activity")
        backend.endActivity(token: displayToken)
    }
}