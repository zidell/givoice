import AppKit

/// What one recording has typed into the target app. Only these characters are
/// ever erased; the editor's contents are never read. Once the user types or
/// clicks (a send button, for instance), what was typed is left alone and only
/// the words after it are typed. Nothing is typed while another app is in front.
final class LiveTyping {
    // A terminal can process each synthetic key before a revision arrives.
    // Avoid probing with text or reading the user's shell buffer.
    static var prefersBubble: Bool {
        let bundle = NSWorkspace.shared.frontmostApplication?.bundleIdentifier ?? ""
        return ["com.apple.Terminal", "com.googlecode.iterm2", "com.mitchellh.ghostty",
                "org.alacritty", "net.kovidgoyal.kitty", "com.github.wez.wezterm"].contains(bundle)
    }

    static let marker: Int64 = 0x4756_4c56

    private(set) var written = ""
    /// Words the user has already taken over; never typed again.
    private(set) var sentWords = 0
    let target: pid_t?
    private var monitor: Any?

    init(ignoring keys: Set<UInt16>) {
        target = NSWorkspace.shared.frontmostApplication?.processIdentifier
        monitor = NSEvent.addGlobalMonitorForEvents(matching: [.keyDown, .leftMouseDown, .rightMouseDown]) {
            [weak self] event in
            guard let self, !self.written.isEmpty else { return }
            if event.cgEvent?.getIntegerValueField(.eventSourceUserData) == LiveTyping.marker { return }
            if event.type == .keyDown && keys.contains(event.keyCode) { return }
            self.sentWords += Self.words(self.written).count
            self.written = ""
        }
    }

    deinit { if let monitor { NSEvent.removeMonitor(monitor) } }

    var usable: Bool { target == NSWorkspace.shared.frontmostApplication?.processIdentifier }
    var wrote: Bool { !written.isEmpty || sentWords > 0 }

    private static func words(_ text: String) -> [Substring] { text.split(whereSeparator: \.isWhitespace) }

    /// What of the whole utterance still belongs in the field.
    func remaining(of text: String) -> String {
        let rest = sentWords == 0 ? text : Self.words(text).dropFirst(sentWords).joined(separator: " ")
        return rest
    }

    /// Characters to erase from the end and text to append to reach `text`.
    static func change(from written: String, to text: String) -> (erase: Int, append: String) {
        let old = Array(written), new = Array(text)
        var same = 0
        while same < old.count && same < new.count && old[same] == new[same] { same += 1 }
        return (old.count - same, String(new[same...]))
    }

    /// Erases the changed end and returns the text still to be inserted.
    func rewind(to text: String) -> String {
        let change = Self.change(from: written, to: text)
        for _ in 0..<change.erase { post(key: 51) }
        written = String(written.dropLast(change.erase))
        return change.append
    }

    func update(_ utterance: String) {
        guard usable else { return }
        let text = remaining(of: utterance)
        let append = rewind(to: text)
        let units = Array(append.utf16)
        var start = 0
        while start < units.count {
            var end = min(start + 16, units.count)
            // Keep a surrogate pair together.
            if end < units.count && UTF16.isLeadSurrogate(units[end - 1]) { end -= 1 }
            post(key: 0, text: Array(units[start..<end]))
            start = end
        }
        written += append
    }

    private func post(key: CGKeyCode, text: [UniChar] = []) {
        let source = CGEventSource(stateID: .privateState)
        for down in [true, false] {
            guard let event = CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: down) else { return }
            event.flags = []
            if !text.isEmpty { event.keyboardSetUnicodeString(stringLength: text.count, unicodeString: text) }
            event.setIntegerValueField(.eventSourceUserData, value: Self.marker)
            event.post(tap: .cgSessionEventTap)
        }
    }
}
