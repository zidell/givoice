import XCTest
@testable import Givoice

final class RecordingTriggerTests: XCTestCase {
    func testLegacyAndMultipleBindings() {
        var settings = Settings()
        settings.shortcut = "right_command"
        XCTAssertEqual(settings.recordingShortcuts, ["right_command"])
        settings.shortcuts = ["right_command", "right_alt", "f8", "right_option"]
        XCTAssertEqual(settings.recordingShortcuts, ["right_command", "right_option", "f8"])
        settings.shortcuts = []
        XCTAssertEqual(settings.recordingShortcuts, ["right_command"])
    }
    func testOppositeModifiersDoNotHideTheOwnersRelease() {
        let leftCommandHeld: UInt64 = (1 << 20) | 0x8
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 55, flags: leftCommandHeld), true)
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 54, flags: leftCommandHeld), false)
        let rightOptionHeld: UInt64 = (1 << 19) | 0x40
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 58, flags: rightOptionHeld), false)
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 61, flags: rightOptionHeld), true)
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 54, flags: 1 << 20), true)
        XCTAssertEqual(RecordingTriggerState.modifierPressed(code: 54, flags: 0), false)
    }
    func testOverlappingTriggersAndUnpairedRelease() {
        var state = RecordingTriggerState()
        XCTAssertTrue(state.accepts(code: 54, pressed: true))
        XCTAssertFalse(state.accepts(code: 100, pressed: true))
        XCTAssertFalse(state.accepts(code: 100, pressed: false))
        XCTAssertEqual(state.held, 54)
        XCTAssertTrue(state.accepts(code: 54, pressed: false))
        XCTAssertNil(state.held)
        XCTAssertFalse(state.accepts(code: 100, pressed: false))
        XCTAssertTrue(state.accepts(code: 100, pressed: true))
        XCTAssertTrue(state.accepts(code: 100, pressed: false))
    }
}
