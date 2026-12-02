/// The first pressed trigger owns its release, even when bindings change.
struct RecordingTriggerState {
    private(set) var held: UInt16?
    // Side-specific flags from IOKit/hidsystem/IOLLEvent.h distinguish a
    // released right modifier while its left counterpart remains pressed.
    static func modifierPressed(code: UInt16, flags: UInt64) -> Bool? {
        let family: (UInt64, UInt64, UInt64)
        switch code {
        case 59: family = (1 << 18, 0x2001, 0x1)
        case 62: family = (1 << 18, 0x2001, 0x2000)
        case 56: family = (1 << 17, 0x6, 0x2)
        case 60: family = (1 << 17, 0x6, 0x4)
        case 55: family = (1 << 20, 0x18, 0x8)
        case 54: family = (1 << 20, 0x18, 0x10)
        case 58: family = (1 << 19, 0x60, 0x20)
        case 61: family = (1 << 19, 0x60, 0x40)
        default: return nil
        }
        return flags & family.1 != 0 ? flags & family.2 != 0 : flags & family.0 != 0
    }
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
