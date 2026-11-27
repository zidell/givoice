import AppKit
import QuartzCore

enum OverlayPosition: String, CaseIterable {
    case hidden = "hidden"
    case topLeft = "top_left"
    case topCenter = "top_center"
    case topRight = "top_right"
    case center = "center"
    case bottomLeft = "bottom_left"
    case bottomCenter = "bottom_center"
    case bottomRight = "bottom_right"
    case minimalTopLeft = "minimal_top_left"
    case minimalTopCenter = "minimal_top_center"
    case minimalTopRight = "minimal_top_right"
    case minimalCenter = "minimal_center"
    case minimalBottomLeft = "minimal_bottom_left"
    case minimalBottomCenter = "minimal_bottom_center"
    case minimalBottomRight = "minimal_bottom_right"

    var isMinimal: Bool { rawValue.hasPrefix("minimal_") }
    private var direction: String { isMinimal ? String(rawValue.dropFirst(8)) : rawValue }

    var title: String {
        if self == .hidden { return "표시 안 함" }
        let names = ["top_left": "상단 왼쪽", "top_center": "상단 중앙", "top_right": "상단 오른쪽",
                     "center": "정중앙", "bottom_left": "하단 왼쪽",
                     "bottom_center": "하단 중앙", "bottom_right": "하단 오른쪽"]
        return (isMinimal ? "미니멀 · " : "기본 · ") + (names[direction] ?? "하단 중앙")
    }

    /// 위젯을 아예 띄우지 않는 설정인지 여부.
    var showsWidget: Bool { self != .hidden }

    /// 화면 여백(visibleFrame) 안에서 주어진 크기의 창이 놓일 왼쪽 아래 좌표.
    func origin(in frame: NSRect, size: NSSize, margin: CGFloat? = nil) -> NSPoint {
        let margin = margin ?? (isMinimal ? 8 : 40)
        let x: CGFloat
        switch direction {
        case "top_left", "bottom_left": x = frame.minX + margin
        case "top_right", "bottom_right": x = frame.maxX - size.width - margin
        default: x = frame.midX - size.width / 2
        }
        let y: CGFloat
        switch direction {
        case "top_left", "top_center", "top_right": y = frame.maxY - size.height - margin
        case "hidden", "center": y = frame.midY - size.height / 2
        default: y = frame.minY + margin
        }
        return NSPoint(x: x, y: y)
    }
}

final class RecordingOverlay {
    enum State {
        case recording
        case transcribing
        case cancelled
        case failed
        case microphoneError
        case apiSetupRequired

        var title: String {
            switch self {
            case .recording: return "🔴  녹음 중"
            case .transcribing: return "⏳  변환 중…"
            case .cancelled: return "녹음 취소됨"
            case .failed: return "변환 실패"
            case .microphoneError: return "마이크 오류"
            case .apiSetupRequired: return "API 설정 필요"
            }
        }
    }

    private var minimal = false
    private var width: CGFloat { minimal ? 72 : 260 }
    private var height: CGFloat { minimal ? 30 : 52 }
    private let dot = CALayer()
    private var elapsed = "00:00"
    private let spinner = NSTextField(labelWithString: "")
    private let spinnerFrames = ["⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧"]
    private var phase: Double = 0
    private let window: NSPanel
    private let label: NSTextField
    private var bars: [CALayer] = []
    private var levels = Array(repeating: CGFloat(0), count: 5)
    private var state: State?

    init() {
        window = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 260, height: 52),
                         styleMask: [.borderless, .nonactivatingPanel],
                         backing: .buffered, defer: false)
        window.level = .floating
        window.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
        window.isOpaque = false
        window.backgroundColor = .clear
        window.hasShadow = true
        window.ignoresMouseEvents = true

        let content = NSView(frame: NSRect(x: 0, y: 0, width: 260, height: 52))
        content.wantsLayer = true
        content.layer?.backgroundColor = NSColor(calibratedWhite: 0.1, alpha: 0.9).cgColor
        content.layer?.cornerRadius = 26
        content.layer?.masksToBounds = true
        window.contentView = content

        label = NSTextField(labelWithString: "")
        label.frame = NSRect(x: 20, y: 15, width: 165, height: 22)
        label.font = .systemFont(ofSize: 14, weight: .medium)
        label.textColor = .white
        label.alignment = .left
        content.addSubview(label)
        dot.frame = NSRect(x: 11, y: 11, width: 8, height: 8)
        dot.cornerRadius = 4
        dot.isHidden = true
        content.layer?.addSublayer(dot)
        spinner.frame = NSRect(x: 7, y: 6, width: 14, height: 18)
        spinner.font = .systemFont(ofSize: 13)
        spinner.textColor = NSColor(calibratedWhite: 0.69, alpha: 1)
        spinner.alignment = .center
        spinner.isHidden = true
        content.addSubview(spinner)

        for index in 0..<5 {
            let bar = CALayer()
            bar.frame = NSRect(x: 210 + CGFloat(index) * 7, y: 24, width: 3, height: 4)
            bar.backgroundColor = NSColor(calibratedRed: 1, green: 0.28, blue: 0.28, alpha: 1).cgColor
            bar.cornerRadius = 1.5
            content.layer?.addSublayer(bar)
            bars.append(bar)
        }
    }

    func show(_ state: State, position: OverlayPosition = .bottomCenter) {
        levels = Array(repeating: 0, count: 5)
        if state == .recording { elapsed = "00:00" }
        minimal = position.isMinimal
        self.state = state
        window.setContentSize(NSSize(width: width, height: height))
        window.contentView?.layer?.cornerRadius = height / 2
        label.frame = minimal ? NSRect(x: 28, y: 6, width: 44, height: 18)
                              : NSRect(x: 20, y: 15, width: 165, height: 22)
        label.font = minimal ? .monospacedDigitSystemFont(ofSize: 13, weight: .medium)
                             : .systemFont(ofSize: 14, weight: .medium)
        label.textColor = .white
        label.stringValue = minimal ? elapsed : state.title
        dot.isHidden = !minimal || state != .recording
        spinner.isHidden = !minimal || state != .transcribing
        phase = 0
        dot.frame = NSRect(x: 8, y: 9, width: 12, height: 12)
        dot.cornerRadius = 6
        dot.backgroundColor = NSColor.systemRed.cgColor
        tick(levels: nil)
        let pointer = NSEvent.mouseLocation
        let screen = NSScreen.screens.first { $0.frame.contains(pointer) } ?? NSScreen.main
        if let frame = screen?.visibleFrame {
            window.setFrameOrigin(position.origin(in: frame, size: NSSize(width: width, height: height)))
        }
        window.orderFrontRegardless()
    }

    func updateRecordingTime(_ seconds: Int, warning: Bool) {
        let elapsed = String(format: "%02d:%02d", seconds / 60, seconds % 60)
        self.elapsed = elapsed
        if minimal {
            label.stringValue = elapsed
            label.textColor = warning ? .systemRed : .white
            return
        }
        let title = "🔴  녹음 중 (\(elapsed))"
        let styled = NSMutableAttributedString(string: title, attributes: [
            .font: NSFont.systemFont(ofSize: 14, weight: .medium),
            .foregroundColor: NSColor.white,
        ])
        let timeRange = (title as NSString).range(of: "(\(elapsed))")
        styled.addAttribute(.font, value: NSFont.systemFont(ofSize: 14, weight: .regular),
                            range: timeRange)
        styled.addAttribute(.foregroundColor, value: warning
                            ? NSColor(calibratedRed: 1, green: 0.35, blue: 0.35, alpha: 1)
                            : NSColor.white.withAlphaComponent(0.5),
                            range: timeRange)
        label.attributedStringValue = styled
    }

    func tick(levels: [CGFloat]?) {
        self.levels = levels ?? Array(repeating: 0, count: 5)
        if !spinner.isHidden {
            spinner.stringValue = spinnerFrames[Int(phase) % spinnerFrames.count]
            phase += 0.4
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        let combined = min(1, max(0, self.levels.max() ?? 0))
        let diameter = 6 + combined * 12
        dot.frame = NSRect(x: 14 - diameter / 2, y: 15 - diameter / 2,
                           width: diameter, height: diameter)
        dot.cornerRadius = diameter / 2
        for (index, bar) in bars.enumerated() {
            bar.isHidden = minimal
            let barHeight = 4 + self.levels[index] * 24
            bar.backgroundColor = NSColor(calibratedRed: 1, green: 0.28, blue: 0.28, alpha: 1).cgColor
            bar.frame = NSRect(x: 210 + CGFloat(index) * 7,
                               y: (height - barHeight) / 2,
                               width: 3, height: barHeight)
        }
        CATransaction.commit()
    }

    func hide() {
        levels = Array(repeating: 0, count: 5)
        window.orderOut(nil)
    }
}
