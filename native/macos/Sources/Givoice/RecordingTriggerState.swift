/// The first pressed trigger owns its release, even when bindings change.
struct RecordingTriggerState {
    private(set) var held: UInt16?
    mutating func accepts(code: UInt16, pressed: Bool) -> Bool {
        if pressed {
            guard held == nil || held == code else { return false }
            held = code
        } else {
            guard held == code else { return false }
            held = nil
        }
        return true
    }
}
