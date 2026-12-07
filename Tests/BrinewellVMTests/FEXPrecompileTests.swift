import AppKit
import XCTest
@testable import BrinewellVMRuntime

final class FEXPrecompileTests: XCTestCase {
    private func message(_ phase: String, run: String = "run-1", completed: Int = 0, total: Int = 10, current: String = "/guest/foo.dll") -> FEXPrecompileMessage {
        let json: [String: Any] = ["v": 1, "run_id": run, "app_id": "42", "phase": phase,
                                   "completed": completed, "total": total, "current": current]
        let data = try! JSONSerialization.data(withJSONObject: json, options: [.sortedKeys])
        return FEXPrecompileMessage(line: "fex-precompile " + String(decoding: data, as: UTF8.self))!
    }

    func testParsingAndValidation() {
        let value = message("proton", completed: 2)
        XCTAssertEqual(value.runId, "run-1")
        XCTAssertEqual(value.appId, "42")
        XCTAssertEqual(value.completed, 2)
        XCTAssertNil(FEXPrecompileMessage(line: "other {}"))
        XCTAssertNil(FEXPrecompileMessage(line: "fex-precompile {bad}"))
        XCTAssertNil(FEXPrecompileMessage(line: "fex-precompile {\"v\":2}"))
        XCTAssertNil(FEXPrecompileMessage(line: "fex-precompile {\"v\":1,\"run_id\":\"r\",\"app_id\":\"a\",\"phase\":\"unknown\",\"completed\":0,\"total\":1,\"current\":\"\"}"))
    }

    func testPhasesAndFinishedRunRejection() {
        var state = FEXPrecompileState()
        state.receive(message("scanning", total: 0))
        XCTAssertNil(state.fractionCompleted)
        XCTAssertEqual(state.total, 0)
        for (phase, count) in [("proton", 1), ("neptune", 3), ("game", 7)] {
            state.receive(message(phase, completed: count))
            XCTAssertEqual(state.phase.rawValue, phase)
            XCTAssertEqual(state.completed, count)
            XCTAssertEqual(state.currentModule, "foo.dll")
        }
        state.receive(message("scanning", completed: 0, total: 0))
        state.receive(message("proton", completed: 1, total: 10))
        XCTAssertEqual(state.phase, .game)
        XCTAssertEqual(state.completed, 7)
        XCTAssertEqual(state.total, 10)
        XCTAssertEqual(state.fractionCompleted!, 0.7, accuracy: 0.001)
        state.receive(message("done", completed: 10))
        XCTAssertNil(state.runId)
        state.receive(message("game", completed: 8))
        XCTAssertNil(state.runId)
        state.receive(message("scanning", run: "run-2"))
        state.receive(message("game"))
        XCTAssertEqual(state.runId, "run-2")
    }

    func testCancellationAndFailureDismiss() {
        for terminal in ["cancelled", "failed"] {
            var state = FEXPrecompileState()
            state.receive(message("proton"))
            state.receive(message(terminal))
            XCTAssertNil(state.runId)
            state.receive(message("game"))
            XCTAssertNil(state.runId)
        }
    }

    func testWatchdogExpiresAfterFifteenSeconds() {
        var state = FEXPrecompileState()
        let now = Date(timeIntervalSince1970: 100)
        state.receive(message("scanning"), at: now)
        state.expire(at: now.addingTimeInterval(14.99))
        XCTAssertNotNil(state.runId)
        state.expire(at: now.addingTimeInterval(15))
        XCTAssertNil(state.runId)
        state.receive(message("game"), at: now.addingTimeInterval(16))
        XCTAssertNil(state.runId)
    }

    @MainActor func testOverlayDoesNotInterceptInput() {
        let overlay = FEXPrecompileOverlayView(state: FEXPrecompileState())
        overlay.frame = NSRect(x: 0, y: 0, width: 420, height: 100)
        XCTAssertNil(overlay.hitTest(NSPoint(x: 10, y: 10)))
    }

    func testScanningOnlyRunDismissesOnDone() {
        var state = FEXPrecompileState()
        state.receive(message("scanning", completed: 0, total: 0, current: ""))
        XCTAssertEqual(state.runId, "run-1")
        XCTAssertNil(state.fractionCompleted)
        state.receive(message("done", completed: 0, total: 0, current: ""))
        XCTAssertNil(state.runId)
    }

    @MainActor func testScanningOverlayLaysOutImmediately() {
        var state = FEXPrecompileState()
        state.receive(message("scanning", completed: 0, total: 0, current: ""))
        let container = NSView(frame: NSRect(x: 0, y: 0, width: 1280, height: 800))
        let overlay = FEXPrecompileOverlayView(state: state)
        container.addSubview(overlay)
        NSLayoutConstraint.activate([
            overlay.widthAnchor.constraint(equalToConstant: 420),
            overlay.centerXAnchor.constraint(equalTo: container.centerXAnchor),
            overlay.bottomAnchor.constraint(equalTo: container.bottomAnchor, constant: -32),
        ])
        container.layoutSubtreeIfNeeded()
        XCTAssertEqual(overlay.frame.width, 420, accuracy: 0.5)
        XCTAssertGreaterThan(overlay.frame.height, 40)
        // Heartbeat with identical state and transition to compiling both succeed cleanly.
        overlay.update(state)
        state.receive(message("game", completed: 0, total: 5, current: "game.exe"))
        overlay.update(state)
        container.layoutSubtreeIfNeeded()
        XCTAssertGreaterThan(overlay.frame.height, 40)
    }
}
