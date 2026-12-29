import ApplicationServices
import Foundation

/// Capture only the focused control and the UTF-16 insertion point.
/// Replacements and key actions require exact ownership of the prior text.
struct LiveEditor {
    private let field: AXUIElement
    private let start: Int

    private static func attribute(_ element: AXUIElement, _ name: String) -> CFTypeRef? {
        var value: CFTypeRef?
        guard AXUIElementCopyAttributeValue(element, name as CFString, &value) == .success else { return nil }
        return value
    }

    private static func focused() -> AXUIElement? {
        guard let object = attribute(AXUIElementCreateSystemWide(), kAXFocusedUIElementAttribute),
              CFGetTypeID(object) == AXUIElementGetTypeID() else { return nil }
        let element = object as! AXUIElement
        guard attribute(element, kAXSubroleAttribute) as? String != kAXSecureTextFieldSubrole else { return nil }
        return element
    }

    private static func selection(_ field: AXUIElement) -> CFRange? {
        guard let value = attribute(field, kAXSelectedTextRangeAttribute),
              CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var range = CFRange()
        guard AXValueGetValue(value as! AXValue, .cfRange, &range), range.location >= 0 else { return nil }
        return range
    }

    init?() {
        guard let current = Self.focused(), let range = Self.selection(current), range.length == 0 else { return nil }
        var settable = DarwinBoolean(false)
        var attributes: CFArray?
        guard AXUIElementIsAttributeSettable(current, kAXSelectedTextRangeAttribute as CFString, &settable) == .success,
              settable.boolValue,
              AXUIElementCopyParameterizedAttributeNames(current, &attributes) == .success,
              (attributes as? [String])?.contains(kAXStringForRangeParameterizedAttribute) == true else { return nil }
        field = current
        start = range.location
    }

    static func owns(start: Int, caret: CFRange, written: String, current: String) -> Bool {
        caret.length == 0 && caret.location == start + written.utf16.count &&
            current.utf16.elementsEqual(written.utf16)
    }

    enum Action { case append, replace, verify }

    func prepare(_ written: String, action: Action) -> Bool {
        guard let current = Self.focused(), CFEqual(current, field),
              let caret = Self.selection(field) else { return false }
        if written.isEmpty { return caret.location == start && caret.length == 0 && action != .replace }
        if action == .append, caret.length == 0, caret.location > start,
           let length = Self.attribute(field, kAXNumberOfCharactersAttribute) as? NSNumber,
           caret.location == length.intValue { return true }
        var range = CFRange(location: start, length: written.utf16.count)
        guard caret.location == range.location + range.length, caret.length == 0,
              let parameter = AXValueCreate(.cfRange, &range) else { return false }
        var value: CFTypeRef?
        guard AXUIElementCopyParameterizedAttributeValue(field, kAXStringForRangeParameterizedAttribute as CFString,
                                                         parameter, &value) == .success,
              let text = value as? String, Self.owns(start: start, caret: caret, written: written, current: text)
        else { return false }
        if action != .replace { return true }
        guard AXUIElementSetAttributeValue(field, kAXSelectedTextRangeAttribute as CFString, parameter) == .success,
              let selected = Self.selection(field) else { return false }
        return selected.location == start && selected.length == range.length
    }
}
