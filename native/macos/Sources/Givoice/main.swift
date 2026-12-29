import AppKit
import AVFoundation
import ApplicationServices
import Carbon.HIToolbox
import CoreGraphics
import Foundation
import Sparkle
import Speech

private enum Phase {
    case idle, recording, transcribing
}

/// 녹음 한 번을 전사하는 작업. 녹음이 끝나는 대로 하나씩 생기고, 전사는 서로
/// 겹쳐 돌 수 있지만 결과는 녹음한 순서대로 붙여넣는다.
private final class TranscriptionJob {
    var live: LiveTranscription?
    var written = ""
    var editor: LiveEditor?
    var review = false
    var blocked = false
    var target: pid_t?
    let transcriber = Transcriber()
    var result: Result<String, Error>?
    var submit = false
    var session = UUID()
}

private let keyCodes: [String: CGKeyCode] = [
    "right_option": 61, "right_alt": 61,
    "left_option": 58, "option": 58, "left_alt": 58, "alt": 58,
    "right_ctrl": 62, "left_ctrl": 59, "ctrl": 59,
    "right_shift": 60, "left_shift": 56, "shift": 56,
    "right_command": 54, "right_cmd": 54, "left_cmd": 55, "cmd": 55,
    "enter": 36, "esc": 53, "tab": 48, "space": 49,
    "f1": 122, "f2": 120, "f3": 99, "f4": 118,
    "f5": 96, "f6": 97, "f7": 98, "f8": 100,
    "f9": 101, "f10": 109, "f11": 103, "f12": 111,
]

private let pasteEventMarker: Int64 = 0x47565041535445

private func eventTapCallback(proxy: CGEventTapProxy, type: CGEventType,
                              event: CGEvent, userInfo: UnsafeMutableRawPointer?) -> Unmanaged<CGEvent>? {
    guard let userInfo else { return Unmanaged.passUnretained(event) }
    if event.getIntegerValueField(.eventSourceUserData) == pasteEventMarker {
        return Unmanaged.passUnretained(event)
    }
    let app = Unmanaged<GivoiceApp>.fromOpaque(userInfo).takeUnretainedValue()
    var consumed = false
    if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput {
        DispatchQueue.main.async { app.enableEventTap() }
    } else if type == .flagsChanged || type == .keyDown || type == .keyUp {
        let code = CGKeyCode(event.getIntegerValueField(.keyboardEventKeycode))
        let flags = event.flags
        // The tap source runs on the main run loop, so the phase behind this
        // decision is the same one the handler below will act on.
        consumed = app.consumesFunctionTrigger(code: code) || app.consumesEscape(type: type, code: code) ||
            app.consumesSubmit(type: type, code: code, flags: flags)
        let repeatedSubmit = type == .keyDown && code == 49 &&
            event.getIntegerValueField(.keyboardEventAutorepeat) != 0
        if !repeatedSubmit && (code != 49 || consumed || type != .keyDown) {
            DispatchQueue.main.async { app.handleKeyEvent(type: type, code: code, flags: flags) }
        }
    }
    return consumed ? nil : Unmanaged.passUnretained(event)
}

final class GivoiceApp: NSObject, NSApplicationDelegate, SPUUpdaterDelegate {
    private var settings = Settings.load()
    private var jobs: [TranscriptionJob] = []
    /// 앞선 결과가 붙여넣기 전에 실패했다면, 모든 작업이 끝났을 때 알린다.
    private var pendingFailure: String?
    private struct PendingSegment {
        let segment: PasteSegment
        var prepare: (() -> Bool)?
        var retries = 0
        var previous: String?
    }
    private var pasteQueue: [PendingSegment] = []
    /// 마지막으로 붙여넣은 결과. 포커스가 다른 데로 가서 놓쳤을 때 메뉴에서 다시 붙여넣는다.
    private var lastResult: String?
    private var pasteScheduled = false
    private var continueTurn = false
    private var restartAfterPaste = false
    private var toggleRecording = false {
        didSet { updateSubmitHotKeys() }
    }
    private var submitHotKeys: [EventHotKeyRef] = []
    private var submitHotKeysSuspended = false
    private var typingUntil: TimeInterval = 0
    private var typing: Bool { ProcessInfo.processInfo.systemUptime < typingUntil }

    private func extendTyping() {
        let deadline = ProcessInfo.processInfo.systemUptime + 1
        typingUntil = deadline
        updateSubmitHotKeys()
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self, self.typingUntil == deadline else { return }
            self.updateSubmitHotKeys()
        }
    }
    private var submitKeysDown: Set<CGKeyCode> = []
    private var phase: Phase = .idle {
        didSet {
            guard oldValue != phase else { return }
            updateSubmitHotKeys()
            updateStatusIcon()
            guard (oldValue == .idle) != (phase == .idle) else { return }
            if phase == .idle { unregisterEscapeHotKeys() } else { registerEscapeHotKeys() }
        }
    }
    private var statusItem: NSStatusItem!
    private var statusLine: NSMenuItem!
    private var lastResultItem: NSMenuItem!
    private var recorder: AVAudioRecorder?
    private var spectrumMeter: SpectrumMeter?
    private var recordingCuePlayer: AVAudioPlayer?
    private var preparedCues: [RecordingCue: AVAudioPlayer] = [:]
    private var recordingLimitSound: AVAudioPlayer?
    private var recordingLimitTimer: Timer?
    private var recordingURL: URL?
    private var uploadStream: RecordingUploadStream?
    private var live: LiveTranscription?
    private var liveWritten = ""
    private var liveEditor: LiveEditor?
    private var liveReview = false
    private var liveBlocked = false
    private var deferredPartial: String?
    private var liveTarget: pid_t?
    private var recordingStartedAt: TimeInterval?
    private var recordingLimitMinutes = 30
    private var recordingSecondsShown: Int?
    private var eventTap: CFMachPort?
    private var triggerState = RecordingTriggerState()
    private var escapeMonitor: Any?
    private var escapeHotKeys: [EventHotKeyRef] = []
    private var escapeHotKeyHandler: EventHandlerRef?
    private var keyDown = false
    /// 지금 누르고 있는 키가 녹음을 시작했다면 그 시각. 오래 누른 뒤 떼면 녹음을 끝낸다.
    private var pressStartedRecordingAt: TimeInterval?
    /// 녹음 키를 이보다 오래 누르고 있으면 떼는 순간 녹음을 끝낸다. 더 짧으면 다시 누를 때까지 녹음한다.
    private let holdToTalkThreshold: TimeInterval = 1
    private var escapeKeyDownConsumed = false
    private var session = UUID()
    private var audioOutput: SystemAudioOutput.Snapshot?
    private var wasMuted: Bool?
    private var audioRestoreTimer: Timer?
    private var overlay: RecordingOverlay?
    /// 릴리스 빌드만 업데이트 피드를 갖는다. 개발 빌드는 배포판으로 바꿔치기되지 않도록 업데이트를 찾지 않는다.
    private var updater: SPUStandardUpdaterController?
    private var installOnRestart: (() -> Void)?

    // Sparkle still installs on normal quit. Hold the handler so a tray restart
    // waits for installation instead of racing the replacement of the bundle.
    func updater(_ updater: SPUUpdater, willInstallUpdateOnQuit item: SUAppcastItem,
                 immediateInstallationBlock install: @escaping () -> Void) -> Bool {
        installOnRestart = install
        return true
    }
    private var overlayTimer: Timer?
    private var terminationSignals: [DispatchSourceSignal] = []

    func applicationDidFinishLaunching(_ notification: Notification) {
        DebugLog.shared.setRetention(hours: settings.logRetentionHours)
        DebugLog.shared.record("app start shortcut=\(settings.shortcut)")
        if SystemAudioOutput.restoreLeftoverMute() {
            DebugLog.shared.record("audio unmuted after a previous run ended while muted")
        }
        installTerminationSignals()
        // 앱을 옮기거나 다시 설치해도 등록된 로그인 실행 항목이 지금 실행본을 가리키게 한다.
        if LoginItem.isEnabled && !LoginItem.managedBySupervisor {
            do { try LoginItem.set(true) } catch {
                DebugLog.shared.record("login startup refresh failed type=\(type(of: error))")
            }
        }
        NSApp.setActivationPolicy(.accessory)
        if Bundle.main.object(forInfoDictionaryKey: "SUFeedURL") != nil {
            updater = SPUStandardUpdaterController(startingUpdater: true, updaterDelegate: self,
                                                   userDriverDelegate: nil)
        }
        setupMenu()
        prepareRecordingCues()
        installEventTap()
        installEscapeMonitor()
        installEscapeHotKey()
    }

    func applicationWillTerminate(_ notification: Notification) {
        DebugLog.shared.record("app terminate; cancelling and restoring audio")
        cleanUpForExit()
    }

    /// launchctl kickstart -k 같은 재시작은 SIGTERM으로 끝내는데, 그대로 두면 정리 없이 죽어
    /// 녹음 중 걸어 둔 시스템 음소거가 남는다. 정상 종료와 같은 정리를 거친 뒤 끝낸다.
    private func installTerminationSignals() {
        for number in [SIGTERM, SIGINT] {
            signal(number, SIG_IGN)
            let source = DispatchSource.makeSignalSource(signal: number, queue: .main)
            source.setEventHandler { [weak self] in
                DebugLog.shared.record("signal \(number) received; cancelling and restoring audio")
                self?.cleanUpForExit()
                exit(0)
            }
            source.resume()
            terminationSignals.append(source)
        }
    }

    private func cleanUpForExit() {
        continueTurn = false
        restartAfterPaste = false
        toggleRecording = false
        if let escapeMonitor {
            NSEvent.removeMonitor(escapeMonitor)
            self.escapeMonitor = nil
        }
        unregisterEscapeHotKeys()
        if let escapeHotKeyHandler {
            RemoveEventHandler(escapeHotKeyHandler)
            self.escapeHotKeyHandler = nil
        }
        discardRecording()
        cancelTranscriptions()
    }

    private func setupMenu() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let url = Bundle.main.url(forResource: "givoice-menu", withExtension: "png"),
           let icon = NSImage(contentsOf: url) {
            icon.size = NSSize(width: 18, height: 18)
            icon.isTemplate = true
            statusItem.button?.image = icon
            statusItem.button?.imagePosition = .imageOnly
        }
        let menu = NSMenu()
        // 마지막 결과 항목을 결과가 있을 때만 켜려고 자동 활성화를 끈다.
        menu.autoenablesItems = false
        statusLine = NSMenuItem(title: "준비됨", action: nil, keyEquivalent: "")
        statusLine.isEnabled = false
        menu.addItem(statusLine)
        lastResultItem = NSMenuItem(title: "", action: #selector(pasteLastResult(_:)), keyEquivalent: "")
        menu.addItem(lastResultItem)
        updateLastResultItem()
        menu.addItem(.separator())
        menu.addItem(NSMenuItem(title: "설정…", action: #selector(showSettings(_:)), keyEquivalent: ","))
        menu.addItem(NSMenuItem(title: "로그 및 녹음 원본 폴더", action: #selector(openLog(_:)), keyEquivalent: ""))
        menu.addItem(.separator())
        let version = Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "개발 버전"
        let versionItem = NSMenuItem(title: "버전 \(version)", action: nil, keyEquivalent: "")
        versionItem.isEnabled = false
        menu.addItem(versionItem)
        menu.addItem(NSMenuItem(title: "재실행", action: #selector(restart(_:)), keyEquivalent: ""))
        menu.addItem(NSMenuItem(title: "종료", action: #selector(quit(_:)), keyEquivalent: "q"))
        for item in menu.items where item.action != nil { item.target = self }
        if let updater {
            let updateItem = NSMenuItem(title: "업데이트 확인…",
                                        action: #selector(SPUStandardUpdaterController.checkForUpdates(_:)),
                                        keyEquivalent: "")
            updateItem.target = updater
            menu.insertItem(updateItem, at: menu.index(of: versionItem) + 1)
        }
        statusItem.menu = menu
    }

    private func setStatus(_ message: String) {
        statusLine.title = message
    }

    private func updateLastResultItem() {
        guard let lastResultItem else { return }
        guard let lastResult else {
            lastResultItem.title = "다시 붙여넣기 (결과 없음)"
            lastResultItem.isEnabled = false
            return
        }
        let line = lastResult.split(whereSeparator: \.isNewline).joined(separator: " ")
        let preview = line.count > 24 ? line.prefix(24) + "…" : line
        lastResultItem.title = "다시 붙여넣기: \u{201C}\(preview)\u{201D}"
        lastResultItem.isEnabled = true
    }

    /// 메뉴 막대 메뉴는 앞에 있던 앱의 포커스를 빼앗지 않으니, 메뉴가 닫히고 나면
    /// 사용자가 마지막으로 커서를 둔 곳에 그대로 붙여넣는다. 첫 붙여넣기 때 Enter만
    /// 제자리에 들어갔을 수 있어, 두 번 전송되지 않도록 자동 Enter는 붙이지 않는다.
    @objc private func pasteLastResult(_ sender: Any?) {
        guard let text = lastResult else { return }
        DebugLog.shared.record("last result pasted again characters=\(text.count)")
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.15) { [weak self] in
            self?.paste(text, autoSend: false)
        }
    }

    /// 메뉴 막대 아이콘을 현재 상태에 맞춰 물들인다. 녹음 위젯을 "표시 안 함"으로
    /// 둔 사용자에게는 이 색이 녹음 중인지 알 수 있는 유일한 단서다.
    private func updateStatusIcon() {
        guard let button = statusItem?.button else { return }
        switch phase {
        case .idle: button.contentTintColor = nil
        case .recording: button.contentTintColor = .systemRed
        case .transcribing: button.contentTintColor = .systemOrange
        }
    }

    private func installEventTap() {
        let mask = (CGEventMask(1) << CGEventType.flagsChanged.rawValue)
            | (CGEventMask(1) << CGEventType.keyDown.rawValue)
            | (CGEventMask(1) << CGEventType.keyUp.rawValue)
        let context = Unmanaged.passUnretained(self).toOpaque()
        guard let tap = CGEvent.tapCreate(tap: .cgSessionEventTap, place: .headInsertEventTap,
                                          options: .defaultTap, eventsOfInterest: mask,
                                          callback: eventTapCallback, userInfo: context) else {
            DebugLog.shared.record("event tap creation failed accessibility=\(AXIsProcessTrusted()) post=\(CGPreflightPostEventAccess()) listen=\(CGPreflightListenEventAccess())")
            let options = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
            _ = AXIsProcessTrustedWithOptions(options)
            setStatus("손쉬운 사용 권한을 허용한 뒤 앱을 다시 실행해 주세요")
            return
        }
        eventTap = tap
        let source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0)
        CFRunLoopAddSource(CFRunLoopGetMain(), source, .commonModes)
        CGEvent.tapEnable(tap: tap, enable: true)
        DebugLog.shared.record("event tap enabled")
    }

    // Some focused applications do not forward Escape to the session event tap,
    // even though modifier changes for the recording shortcut still arrive.
    // Keep a dedicated global monitor as a fallback so the visible recording
    // overlay can always be cancelled.
    private func installEscapeMonitor() {
        escapeMonitor = NSEvent.addGlobalMonitorForEvents(matching: .keyDown) { [weak self] event in
            guard event.keyCode == 53 else { return }
            DispatchQueue.main.async {
                guard let self, self.phase != .idle else { return }
                DebugLog.shared.record("escape received by global monitor; cancelling recording/transcription")
                self.cancelRecording()
            }
        }
        DebugLog.shared.record("global escape monitor \(escapeMonitor == nil ? "unavailable" : "enabled")")
    }

    // Registering Escape as a hot key provides a separate delivery path from
    // event taps and event monitors, including for keyboard remappers.
    private func installEscapeHotKey() {
        var eventType = EventTypeSpec(eventClass: OSType(kEventClassKeyboard),
                                      eventKind: UInt32(kEventHotKeyPressed))
        let context = Unmanaged.passUnretained(self).toOpaque()
        let handlerStatus = InstallEventHandler(GetApplicationEventTarget(), { _, event, userInfo in
            guard let userInfo else { return noErr }
            let app = Unmanaged<GivoiceApp>.fromOpaque(userInfo).takeUnretainedValue()
            var identifier = EventHotKeyID()
            guard let event,
                  GetEventParameter(event, EventParamName(kEventParamDirectObject),
                    EventParamType(typeEventHotKeyID), nil,
                    numericCast(MemoryLayout<EventHotKeyID>.size), nil, &identifier) == noErr else { return noErr }
            DispatchQueue.main.async {
                if identifier.id >= 100 {
                    app.submitTurn()
                    return
                }
                guard app.phase != .idle else { return }
                DebugLog.shared.record("escape received by global hot key; cancelling recording/transcription")
                app.cancelRecording()
            }
            return noErr
        }, 1, &eventType, context, &escapeHotKeyHandler)
        if handlerStatus != noErr {
            DebugLog.shared.record("global escape hot key handler failed status=\(handlerStatus)")
            escapeHotKeyHandler = nil
        }
    }

    // A registered hot key swallows Escape for every other application, so it
    // must only exist while a recording or a transcription is cancellable.
    private func registerEscapeHotKeys() {
        guard escapeHotKeyHandler != nil, escapeHotKeys.isEmpty else { return }
        // A hold-to-record shortcut is commonly still held when Escape is
        // pressed. Carbon hot keys match modifiers exactly, so register every
        // combination of the standard modifier keys as an Escape cancellation.
        let modifierSets: [UInt32] = (0..<16).map { mask in
            var modifiers: UInt32 = 0
            if mask & 1 != 0 { modifiers |= UInt32(cmdKey) }
            if mask & 2 != 0 { modifiers |= UInt32(optionKey) }
            if mask & 4 != 0 { modifiers |= UInt32(controlKey) }
            if mask & 8 != 0 { modifiers |= UInt32(shiftKey) }
            return modifiers
        }
        for (index, modifiers) in modifierSets.enumerated() {
            let hotKeyID = EventHotKeyID(signature: OSType(0x4B534553), id: UInt32(index + 1)) // "KSES"
            var hotKey: EventHotKeyRef?
            let status = RegisterEventHotKey(UInt32(kVK_Escape), modifiers, hotKeyID,
                                              GetApplicationEventTarget(), 0, &hotKey)
            if status == noErr, let hotKey {
                escapeHotKeys.append(hotKey)
            } else {
                DebugLog.shared.record("global escape hot key registration failed modifiers=0x\(String(modifiers, radix: 16)) status=\(status)")
            }
        }
        DebugLog.shared.record("global escape hot keys registered count=\(escapeHotKeys.count)")
    }

    private func unregisterEscapeHotKeys() {
        guard !escapeHotKeys.isEmpty else { return }
        escapeHotKeys.forEach { _ = UnregisterEventHotKey($0) }
        escapeHotKeys = []
        DebugLog.shared.record("global escape hot keys unregistered")
    }

    private var canSubmitTurn: Bool {
        phase == .recording && toggleRecording && overlayPosition.showsWidget &&
            !triggerKeyCodes.contains(49)
    }

    private func updateSubmitHotKeys() {
        if !canSubmitTurn { typingUntil = 0 }
        if !canSubmitTurn || submitHotKeysSuspended || typing {
            submitHotKeys.forEach { _ = UnregisterEventHotKey($0) }
            submitHotKeys = []
        } else if submitHotKeys.isEmpty, escapeHotKeyHandler != nil {
            for (index, code) in [kVK_Space].enumerated() {
                var hotKey: EventHotKeyRef?
                let identifier = EventHotKeyID(signature: OSType(0x4B534553), id: UInt32(100 + index))
                if RegisterEventHotKey(UInt32(code), 0, identifier,
                    GetApplicationEventTarget(), 0, &hotKey) == noErr, let hotKey {
                    submitHotKeys.append(hotKey)
                }
            }
        }
    }

    func consumesSubmit(type: CGEventType, code: CGKeyCode, flags: CGEventFlags) -> Bool {
        if type == .keyDown && canSubmitTurn && !submitKeysDown.contains(code) &&
            flags.intersection([.maskCommand, .maskControl, .maskAlternate]).isEmpty {
            // Printable key positions, Tab, backspace, forward delete and numeric keypad.
            switch Int(code) {
            case 0...35, 37...48, 50, 51, 65, 67, 69, 75, 78, 81...89, 91...95, 117:
                extendTyping()
            case 49 where typing && !flags.contains(.maskShift):
                extendTyping()
                return false
            default: break
            }
        }
        guard code == 49 else { return false }
        if type == .keyUp, submitKeysDown.remove(code) != nil { return true }
        guard type == .keyDown else { return false }
        if submitKeysDown.contains(code) { return true }
        guard canSubmitTurn,
              flags.intersection([.maskCommand, .maskControl, .maskAlternate, .maskShift]).isEmpty
            else { return false }
        submitKeysDown.insert(code)
        return true
    }

    private func submitTurn() {
        guard canSubmitTurn && !typing else { return }
        continueTurn = true
        stopRecording()
    }

    // Escape belongs to Givoice alone while the overlay is up: cancelling a
    // recording or a transcription must not also close a sheet or drop an
    // editor out of insert mode in the focused application. Consuming the key
    // down keeps it from ever reaching another process, and the matching key up
    // follows it so nothing sees an unpaired release.
    func consumesEscape(type: CGEventType, code: CGKeyCode) -> Bool {
        guard code == 53 else { return false }
        switch type {
        case .keyDown:
            escapeKeyDownConsumed = phase != .idle
            return escapeKeyDownConsumed
        case .keyUp where escapeKeyDownConsumed:
            escapeKeyDownConsumed = false
            return true
        default:
            return false
        }
    }

    func enableEventTap() {
        if let eventTap { CGEvent.tapEnable(tap: eventTap, enable: true) }
        DebugLog.shared.record("event tap reenabled")
    }

    private var triggerKeyCodes: Set<CGKeyCode> {
        Set(settings.recordingShortcuts.compactMap { keyCodes[$0] })
    }
    func consumesFunctionTrigger(code: CGKeyCode) -> Bool {
        (code == 100 || code == 101) && (triggerKeyCodes.contains(code) || triggerState.held == code)
    }
    func handleKeyEvent(type: CGEventType, code: CGKeyCode, flags: CGEventFlags) {
        if type == .keyDown && code == 49 && !triggerKeyCodes.contains(code) {
            if flags.intersection([.maskCommand, .maskControl, .maskAlternate, .maskShift]).isEmpty {
                submitTurn()
            }
            return
        }
        if triggerKeyCodes.contains(code) || code == 53 || code == 57 || code == 61 {
            DebugLog.shared.record("key code=\(code) type=\(type.rawValue) flags=0x\(String(flags.rawValue, radix: 16)) trigger=\(triggerKeyCode()) phase=\(phase) keyDown=\(keyDown)")
        }
        if type == .keyDown && code == 53 {
            DebugLog.shared.record(phase == .idle ? "escape ignored: idle" : "escape cancels recording/transcription")
            if phase != .idle { cancelRecording() }
            return
        }
        guard triggerKeyCodes.contains(code) || triggerState.held == code else { return }
        let pressed: Bool
        if type == .flagsChanged {
            guard let modifierDown = RecordingTriggerState.modifierPressed(code: code, flags: flags.rawValue) else { return }
            pressed = modifierDown
        } else {
            pressed = type == .keyDown
        }
        // Only the key that began this press owns its release. A second
        // configured key cannot stop a held recording or leave a stuck state.
        guard triggerState.accepts(code: code, pressed: pressed) else { return }
        if pressed == keyDown {
            DebugLog.shared.record("trigger duplicate state ignored pressed=\(pressed)")
            return
        }
        keyDown = pressed
        DebugLog.shared.record("trigger state pressed=\(pressed) phase=\(phase)")
        if pressed {
            continueTurn = false
            restartAfterPaste = false
            // 앞선 녹음을 변환하는 중이어도 새 녹음은 바로 받는다.
            if phase != .recording {
                startRecording()
                if phase == .recording { pressStartedRecordingAt = ProcessInfo.processInfo.systemUptime }
            } else {
                stopRecording()
            }
        } else {
            // 짧게 눌렀다 떼면 다시 누를 때까지 녹음하고, 오래 누르고 있었으면 떼는 순간 끝낸다.
            let heldSince = pressStartedRecordingAt
            pressStartedRecordingAt = nil
            if phase == .recording, let heldSince,
               ProcessInfo.processInfo.systemUptime - heldSince >= holdToTalkThreshold {
                stopRecording()
            } else if phase == .recording, heldSince != nil {
                toggleRecording = true
            }
        }
    }

    private func triggerKeyCode() -> CGKeyCode {
        keyCodes[settings.shortcut] ?? 54
    }

    private func prepareRecordingCues() {
        preparedCues.removeAll()
        guard settings.recordingStartSoundVolume > 0 else { return }
        for cue in RecordingCue.allCases { prepareCue(cue) }
    }

    private func prepareCue(_ cue: RecordingCue) {
        guard settings.recordingStartSoundVolume > 0 else { return }
        let sound = cue.make(volume: settings.recordingStartSoundVolume)
        sound?.prepareToPlay()
        preparedCues[cue] = sound
    }

    @discardableResult
    private func playRecordingCue(_ cue: RecordingCue) -> AVAudioPlayer? {
        let sound = preparedCues.removeValue(forKey: cue)
        recordingCuePlayer = sound
        sound?.play()
        DispatchQueue.main.async { [weak self] in self?.prepareCue(cue) }
        return sound
    }

    private func livePartial(_ raw: String, id: UUID) {
        guard session == id, live != nil, recordingURL != nil, !liveBlocked else { return }
        guard liveTarget == NSWorkspace.shared.frontmostApplication?.processIdentifier else {
            liveBlocked = true
            setStatus("입력 창 변경 · 전사 결과를 보관합니다")
            return
        }
        guard !keyDown, !pasteScheduled, pasteQueue.isEmpty else {
            deferredPartial = raw
            return
        }
        deferredPartial = nil
        let text = settings.applyingReplacements(to: cleanText(raw), complete: false)
        guard let space = text.lastIndex(of: " "), !text.contains("[") else { return }
        let prefix = String(text[..<space])
        if !prefix.hasPrefix(liveWritten) && liveEditor == nil {
            liveReview = true
            if LiveEditor.continuation(written: liveWritten, next: prefix) == nil {
                if prefix.count >= liveWritten.count { liveWritten = prefix }
                return
            }
        }
        guard !prefix.isEmpty, prefix != liveWritten,
              pasteLive(prefix, written: liveWritten, editor: liveEditor, target: liveTarget, send: false)
        else { return }
        liveWritten = prefix
    }

    private func startRecording(playStartSound: Bool = true) {
        toggleRecording = false
        if settings.liveModel != nil && (!jobs.isEmpty || pasteScheduled ||
            TranscriptionProvider(apiKey: settings.apiKey) != settings.engine.provider) {
            setStatus("이전 입력과 실시간 전사 설정을 확인하세요")
            return
        }
        DebugLog.shared.record("recording start requested")
        guard recordingLimitSound?.isPlaying != true else {
            setStatus("종료음 재생 중")
            return
        }
        if settings.engine == .system {
            if SFSpeechRecognizer.authorizationStatus() == .notDetermined {
                SFSpeechRecognizer.requestAuthorization { [weak self] _ in
                    DispatchQueue.main.async {
                        guard let self, self.settings.engine == .system, self.phase != .recording else { return }
                        self.startRecording(playStartSound: playStartSound)
                    }
                }
                return
            }
            if let problem = SystemSpeech.problem(language: settings.language) {
                setStatus("시스템 음성 인식 설정 필요")
                let alert = NSAlert()
                alert.messageText = "시스템 음성 인식 설정 필요"
                alert.informativeText = problem
                alert.addButton(withTitle: "확인")
                alert.runModal()
                return
            }
        } else if settings.apiKey.isEmpty {
            setStatus("API 설정 필요")
            showTransientOverlay(.apiSetupRequired)
            return
        }
        let authorization = AVCaptureDevice.authorizationStatus(for: .audio)
        if authorization == .notDetermined {
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] granted in
                DispatchQueue.main.async {
                    guard let self else { return }
                    if granted {
                        guard self.phase != .recording else { return }
                        self.startRecording(playStartSound: playStartSound)
                    } else {
                        DebugLog.shared.record("microphone permission denied")
                        self.setStatus("마이크 권한이 필요합니다")
                        self.showTransientOverlay(.microphoneError)
                    }
                }
            }
            return
        }
        guard authorization == .authorized else {
            DebugLog.shared.record("microphone permission unavailable status=\(authorization.rawValue)")
            setStatus("마이크 권한이 필요합니다")
            showTransientOverlay(.microphoneError)
            return
        }
        session = UUID()
        // Keep file loading and player preparation outside the shortcut path.
        // Each attempt gets its own player so a previous stop cannot cut it off.
        let sound = playStartSound ? playRecordingCue(.start) : recordingCuePlayer
        let chimeEndsAt = sound?.isPlaying == true
            ? ProcessInfo.processInfo.systemUptime + max(0, (sound?.duration ?? 0) - (sound?.currentTime ?? 0)) : nil
        let url = DebugLog.shared.newRecordingURL()
        let format: [String: Any] = [
            AVFormatIDKey: Int(kAudioFormatLinearPCM), AVSampleRateKey: 16_000,
            AVNumberOfChannelsKey: 1, AVLinearPCMBitDepthKey: 16,
            AVLinearPCMIsFloatKey: false, AVLinearPCMIsBigEndianKey: false,
        ]
        do {
            recorder = try AVAudioRecorder(url: url, settings: format)
            guard recorder?.record() == true else { throw NSError(domain: "Givoice", code: 1,
                userInfo: [NSLocalizedDescriptionKey: "마이크를 시작하지 못했습니다."]) }
            let meter = SpectrumMeter()
            do {
                try meter.start()
                spectrumMeter = meter
            } catch {
                DebugLog.shared.record("spectrum meter unavailable: \(error.localizedDescription)")
            }
            recordingURL = url
            // Encode while recording so stopping does not wait for the whole file.
            if let model = settings.liveModel {
                let id = session
                liveTarget = NSWorkspace.shared.frontmostApplication?.processIdentifier
                liveWritten = ""
                liveReview = false
                liveBlocked = false
                deferredPartial = nil
                liveEditor = LiveEditor()
                live = LiveTranscription(settings: settings, model: model, partial: { [weak self] text in
                    DispatchQueue.main.async { [weak self] in self?.livePartial(text, id: id) }
                }, failed: { [weak self] in
                    guard let self, self.session == id, self.live != nil else { return }
                    self.liveBlocked = true
                    self.setStatus("실시간 연결 끊김 · 녹음 원본은 계속 저장합니다")
                })
            }
            uploadStream = settings.engine == .system ? nil : RecordingUploadStream(url: url, live: live)
            refreshPhase()
            recordingStartedAt = ProcessInfo.processInfo.systemUptime
            recordingLimitMinutes = settings.recordingTimeLimitMinutes
            recordingSecondsShown = nil
            let currentSession = session
            let timer = Timer(timeInterval: TimeInterval(recordingLimitMinutes * 60),
                              repeats: false) { [weak self] _ in
                guard let self, self.phase == .recording, self.session == currentSession else { return }
                DebugLog.shared.record("recording time limit reached")
                self.stopRecording(limitReached: true)
                self.playRecordingLimitSound()
            }
            recordingLimitTimer = timer
            RunLoop.main.add(timer, forMode: .common)
            DebugLog.shared.record("recording started")
            if settings.muteDuringRecording {
                if let chimeEndsAt {
                    let remaining = max(0, chimeEndsAt - ProcessInfo.processInfo.systemUptime)
                    DispatchQueue.main.asyncAfter(deadline: .now() + remaining + 0.03) { [weak self] in
                        guard let self, self.phase == .recording, self.session == currentSession else { return }
                        self.muteSystemAudio()
                    }
                } else {
                    muteSystemAudio()
                }
            }
            showActiveOverlay(.recording)
            updateRecordingElapsed()
        } catch {
            DebugLog.shared.record("recording start failed type=\(type(of: error))")
            recordingCuePlayer?.stop()
            recordingCuePlayer = nil
            recorder = nil
            try? FileManager.default.removeItem(at: url)
            setStatus("녹음 오류: \(error.localizedDescription)")
            showTransientOverlay(.microphoneError)
        }
    }

    private func playRecordingLimitSound() {
        guard let url = Bundle.main.url(forResource: "recording-limit", withExtension: "wav"),
              let sound = try? AVAudioPlayer(contentsOf: url) else { return }
        recordingLimitSound = sound
        sound.prepareToPlay()
        sound.play()
    }

    private func stopRecording(limitReached: Bool = false) {
        guard phase == .recording, let url = recordingURL else { return }
        recordingLimitTimer?.invalidate()
        recordingLimitTimer = nil
        recordingStartedAt = nil
        recordingSecondsShown = nil
        DebugLog.shared.record("recording stop requested")
        if let sound = recordingCuePlayer {
            let remaining = max(0, sound.duration - sound.currentTime)
            DispatchQueue.main.asyncAfter(deadline: .now() + remaining + 0.02) { sound.stop() }
        }
        recordingCuePlayer = nil
        spectrumMeter?.stop()
        spectrumMeter = nil
        recorder?.stop()
        recorder = nil
        let upload = uploadStream
        uploadStream = nil
        restoreSystemAudio()
        if !limitReached { playRecordingCue(continueTurn ? .space : .stop) }
        DebugLog.shared.record("recording stopped; audio restore attempted; saved=\(url.lastPathComponent)")
        recordingURL = nil
        let job = TranscriptionJob()
        job.submit = continueTurn
        job.session = session
        jobs.append(job)
        refreshPhase()
        setStatus(limitReached ? "시간 제한 도달 · 변환 중" : transcribingStatus())
        showActiveOverlay(.transcribing)
        if let stream = live {
            live = nil
            job.live = stream
            job.written = liveWritten
            job.editor = liveEditor
            job.review = liveReview
            job.blocked = liveBlocked
            deferredPartial = nil
            liveEditor = nil
            job.target = liveTarget
            guard upload?.finishLive() == true else {
                stream.cancel()
                complete(job, with: .failure(TranscriptionError.invalidResponse))
                return
            }
            stream.finish { [weak self, weak job] result in
                DispatchQueue.main.async {
                    guard let self, let job else { return }
                    self.complete(job, with: result)
                }
            }
            return
        }
        job.transcriber.transcribe(audioURL: url, upload: upload, settings: settings) { [weak self, weak job] result in
            DispatchQueue.main.async {
                guard let self, let job else { return }
                self.complete(job, with: result)
            }
        }
    }

    private func refreshPhase() {
        phase = recordingURL != nil ? .recording :
            (jobs.isEmpty && !(continueTurn && (pasteScheduled || !pasteQueue.isEmpty))) ? .idle : .transcribing
    }

    private func transcribingStatus() -> String {
        jobs.count > 1 ? "변환 중 (\(jobs.count)건) · Esc 취소" : "변환 중 · Esc 취소"
    }

    private func complete(_ job: TranscriptionJob, with result: Result<String, Error>) {
        // 취소된 작업은 목록에서 이미 빠져 있다.
        guard jobs.contains(where: { $0 === job }) else { return }
        job.result = result
        // 먼저 녹음한 것이 끝나기 전까지는 뒤의 결과를 붙여넣지 않고 기다린다.
        while let first = jobs.first, let result = first.result {
            jobs.removeFirst()
            deliver(result, job: first,
                    resume: first.submit && first.session == session && continueTurn)
        }
        maybeStartNextTurn()
        refreshPhase()
        switch phase {
        case .recording:
            break
        case .transcribing:
            setStatus(transcribingStatus())
        case .idle:
            if !showPendingFailure() { hideOverlay() }
        }
    }

    /// 녹음 중이거나 앞선 결과를 기다리느라 미뤄 둔 실패를 이제 알린다.
    private func showPendingFailure() -> Bool {
        guard let failure = pendingFailure else { return false }
        pendingFailure = nil
        setStatus(failure)
        showTransientOverlay(.failed)
        return true
    }

    private func deliver(_ result: Result<String, Error>, job: TranscriptionJob, resume: Bool) {
        switch result {
        case .success(let transcript):
            DebugLog.shared.record("transcription completed characters=\(transcript.count)")
            let text = settings.applyingReplacements(to: transcript)
            guard !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
                if resume { restartAfterPaste = true }
                setStatus("인식된 음성이 없습니다")
                return
            }
            lastResult = text
            updateLastResultItem()
            if resume { restartAfterPaste = true }
            setStatus("완료")
            if job.live != nil {
                if job.review {
                    continueTurn = false
                    restartAfterPaste = false
                }
                guard !job.blocked, !(job.review && text.contains("[")),
                      pasteLive(text, written: job.written, editor: job.editor,
                                target: job.target, send: settings.autoSend && !job.review) else {
                    continueTurn = false
                    restartAfterPaste = false
                    pendingFailure = "실시간 전송 보류 · 마지막 전사 결과를 확인하세요"
                    return
                }
            } else {
                paste(text, autoSend: settings.autoSend)
            }
        case .failure(let error):
            if resume { continueTurn = false }
            DebugLog.shared.record("transcription failed type=\(type(of: error))")
            pendingFailure = error.localizedDescription
        }
    }

    /// Esc는 지금 위젯에 보이는 것을 취소한다. 녹음 중이면 그 녹음만 버리고
    /// 앞서 끝낸 녹음의 변환은 이어 간다. 변환만 남았다면 변환을 모두 취소한다.
    private func cancelRecording() {
        if continueTurn || live != nil {
            pasteQueue = []
            restartAfterPaste = false
        }
        continueTurn = false
        DebugLog.shared.record("recording/transcription cancelled phase=\(phase) pending=\(jobs.count)")
        if phase == .recording {
            discardRecording()
        } else {
            cancelTranscriptions()
        }
        refreshPhase()
        if phase == .transcribing {
            setStatus("녹음 취소됨 · " + transcribingStatus())
            showActiveOverlay(.transcribing)
            return
        }
        if showPendingFailure() { return }
        if statusLine != nil { setStatus("취소됨") }
        showTransientOverlay(.cancelled)
    }

    private func discardRecording() {
        live?.cancel()
        liveEditor = nil
        live = nil
        deferredPartial = nil
        session = UUID()
        recordingLimitTimer?.invalidate()
        recordingLimitTimer = nil
        recordingLimitSound?.stop()
        recordingLimitSound = nil
        recordingStartedAt = nil
        recordingSecondsShown = nil
        recordingCuePlayer?.stop()
        recordingCuePlayer = nil
        spectrumMeter?.stop()
        spectrumMeter = nil
        recorder?.stop()
        recorder = nil
        uploadStream = nil
        // 녹음 중 취소는 버리지만, 녹음을 끝낸 원본은 전사를 취소해도 남긴다.
        if let recordingURL { try? FileManager.default.removeItem(at: recordingURL) }
        recordingURL = nil
        restoreSystemAudio()
    }

    private func cancelTranscriptions() {
        jobs.forEach { $0.live?.cancel(); $0.transcriber.cancel() }
        jobs = []
        pendingFailure = nil
    }

    private func showActiveOverlay(_ state: RecordingOverlay.State) {
        // 위젯을 꺼 두었어도 타이머는 계속 돌려서 메뉴 막대의 경과 시간을 갱신한다.
        if overlayPosition.showsWidget {
            if overlay == nil { overlay = RecordingOverlay() }
            overlay?.show(state, position: overlayPosition)
        } else {
            overlay?.hide()
        }
        overlayTimer?.invalidate()
        let timer = Timer(timeInterval: 0.05, repeats: true) { [weak self] _ in
            guard let self else { return }
            let levels: [CGFloat]?
            if self.phase == .recording {
                self.updateRecordingElapsed()
                levels = self.spectrumMeter?.levels(immediate: self.overlayPosition.isMinimal)
            } else {
                levels = nil
            }
            self.overlay?.tick(levels: levels)
        }
        overlayTimer = timer
        RunLoop.main.add(timer, forMode: .common)
    }

    private func updateRecordingElapsed() {
        guard phase == .recording, let started = recordingStartedAt else { return }
        let seconds = max(0, Int(ProcessInfo.processInfo.systemUptime - started))
        guard recordingSecondsShown != seconds else { return }
        recordingSecondsShown = seconds
        let elapsed = String(format: "%02d:%02d", seconds / 60, seconds % 60)
        setStatus("녹음 중 (\(elapsed)) · Esc 취소")
        overlay?.updateRecordingTime(seconds, warning: seconds >= recordingLimitMinutes * 60 - 60)
    }

    private func showTransientOverlay(_ state: RecordingOverlay.State) {
        overlayTimer?.invalidate()
        overlayTimer = nil
        guard overlayPosition.showsWidget else {
            overlay?.hide()
            return
        }
        if overlay == nil { overlay = RecordingOverlay() }
        overlay?.show(state, position: overlayPosition)
        let currentSession = session
        DispatchQueue.main.asyncAfter(deadline: .now() + 2.5) { [weak self] in
            guard let self, self.session == currentSession, self.phase == .idle else { return }
            self.overlay?.hide()
        }
    }

    private var overlayPosition: OverlayPosition {
        OverlayPosition(rawValue: settings.overlayPosition) ?? .bottomCenter
    }

    private func hideOverlay() {
        overlayTimer?.invalidate()
        overlayTimer = nil
        overlay?.hide()
    }

    /// 결과가 연달아 나와도 앞선 붙여넣기가 끝난 뒤에 이어 붙이도록 줄을 세운다.
    private func pasteLive(_ text: String, written: String, editor: LiveEditor?,
                           target: pid_t?, send: Bool) -> Bool {
        let changed = !text.utf16.starts(with: written.utf16)
        let replace = changed && editor != nil
        guard target == NSWorkspace.shared.frontmostApplication?.processIdentifier,
              !changed || !text.contains("[") else { return false }
        let remaining: String
        if changed && !replace {
            guard let tail = LiveEditor.continuation(written: written, next: text) else { return false }
            remaining = tail
            continueTurn = false
            restartAfterPaste = false
        } else {
            remaining = replace ? text : String(decoding: text.utf16.dropFirst(written.utf16.count), as: UTF16.self)
        }
        let check = { (expected: String, action: LiveEditor.Action) in
            target == NSWorkspace.shared.frontmostApplication?.processIdentifier &&
                (editor?.prepare(expected, action: action) ?? (action != .replace))
        }
        var steps = KeyToken.segments(of: remaining).map { PendingSegment(segment: $0) }
        if !steps.isEmpty {
            let action: LiveEditor.Action = replace ? .replace : text.contains("[") ? .verify : .append
            steps[0].prepare = { check(written, action) }
            steps[0].previous = written
        }
        if send && (!changed || replace) {
            steps.append(PendingSegment(segment: .key(flags: [], code: 36), prepare: {
                text.contains("[") ? target == NSWorkspace.shared.frontmostApplication?.processIdentifier :
                    check(text, .verify)
            }))
        }
        pasteQueue += steps
        if !pasteScheduled { runPaste() }
        return true
    }

    private func paste(_ text: String, autoSend: Bool) {
        pasteQueue += KeyToken.segments(of: text).map { PendingSegment(segment: $0) }
        // 자동 Enter도 마지막 키 조각일 뿐이라, 키 토큰과 같은 경로로 내보낸다.
        if autoSend { pasteQueue.append(PendingSegment(segment: .key(flags: [], code: 36))) }
        if !pasteScheduled { runPaste() }
    }

    /// 조각을 하나씩 내보낸다. 붙여넣기를 비동기로 반영하는 편집기가 있어
    /// 텍스트 뒤에는 조금 더 오래 기다렸다가 다음 조각으로 넘어간다. 마지막
    /// 조각 뒤에도 기다려야 다음 결과가 클립보드를 너무 일찍 덮어쓰지 않는다.
    private func maybeStartNextTurn() {
        guard continueTurn && restartAfterPaste && jobs.isEmpty && recordingURL == nil &&
            !pasteScheduled && pasteQueue.isEmpty else { return }
        continueTurn = false
        restartAfterPaste = false
        startRecording(playStartSound: false)
        toggleRecording = true
        refreshPhase()
    }

    private func runPaste() {
        pasteScheduled = false
        guard !pasteQueue.isEmpty else {
            if let next = deferredPartial, live != nil && !keyDown {
                deferredPartial = nil
                livePartial(next, id: session)
            }
            maybeStartNextTurn()
            return
        }
        // 녹음 단축키를 누르고 있는 동안 키를 보내면 그 수식키가 섞여 들어간다.
        guard !keyDown && !CGEventSource.keyState(.combinedSessionState, key: 49) else {
            schedulePaste(after: 0.05)
            return
        }
        guard let source = CGEventSource(stateID: .hidSystemState) else {
            DebugLog.shared.record("paste dropped: event source unavailable")
            pasteQueue = []
            continueTurn = false
            restartAfterPaste = false
            refreshPhase()
            return
        }
        var segment = pasteQueue.removeFirst()
        if segment.prepare?() == false {
            if segment.retries < 3 {
                segment.retries += 1
                pasteQueue.insert(segment, at: 0)
                schedulePaste(after: 0.06)
                return
            }
            pasteQueue.removeAll()
            continueTurn = false
            restartAfterPaste = false
            if live != nil {
                if let previous = segment.previous { liveWritten = previous }
                liveReview = true
                setStatus("입력 확인 보류 · 녹음과 전사는 계속됩니다")
                return
            }
            pendingFailure = "입력칸이 변경되어 실시간 입력과 전송을 중지했습니다"
            refreshPhase()
            _ = showPendingFailure()
            return
        }
        switch segment.segment {
        case .text(let value):
            NSPasteboard.general.clearContents()
            NSPasteboard.general.setString(value, forType: .string)
            postKey(source: source, code: 9, flags: .maskCommand, hold: 0)
            schedulePaste(after: 0.4)
        case .key(let flags, let code):
            postKey(source: source, code: code, flags: flags, hold: 0.04)
            schedulePaste(after: 0.12)
        }
    }

    private func schedulePaste(after delay: TimeInterval) {
        pasteScheduled = true
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
            self?.runPaste()
        }
    }

    private func postKey(source: CGEventSource, code: CGKeyCode, flags: CGEventFlags,
                         hold: TimeInterval) {
        guard let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false) else { return }
        down.flags = flags
        up.flags = flags
        down.setIntegerValueField(.eventSourceUserData, value: pasteEventMarker)
        up.setIntegerValueField(.eventSourceUserData, value: pasteEventMarker)
        // A previous transcription can finish during a newer toggle recording.
        // Its generated Space must reach the target app through both input paths.
        if code == 49 {
            submitHotKeysSuspended = true
            updateSubmitHotKeys()
            DispatchQueue.main.asyncAfter(deadline: .now() + hold + 0.02) { [weak self] in
                guard let self else { return }
                self.submitHotKeysSuspended = false
                self.updateSubmitHotKeys()
            }
        }
        down.post(tap: .cghidEventTap)
        guard hold > 0 else {
            up.post(tap: .cghidEventTap)
            return
        }
        // 물리 키를 누른 것처럼 잠깐 붙잡고 있어야 받아들이는 앱이 있다.
        DispatchQueue.main.asyncAfter(deadline: .now() + hold) { up.post(tap: .cghidEventTap) }
    }

    private func runAppleScript(_ script: String) -> String? {
        let task = Process()
        task.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        task.arguments = ["-e", script]
        let pipe = Pipe()
        task.standardOutput = pipe
        task.standardError = Pipe()
        guard (try? task.run()) != nil else { return nil }
        task.waitUntilExit()
        guard task.terminationStatus == 0 else { return nil }
        return String(data: pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private func muteSystemAudio() {
        if audioOutput != nil || wasMuted == false {
            restoreSystemAudio()
            if audioOutput != nil || wasMuted == false {
                DebugLog.shared.record("audio mute state retained while restore is pending")
                return
            }
        }
        if let output = SystemAudioOutput.capture() {
            audioOutput = output
            DebugLog.shared.record("audio output captured muted=\(output.wasMuted)")
            guard !output.wasMuted else { return }
            guard let volume = output.volume, volume > 0 else {
                if SystemAudioOutput.setMuted(true, on: output) {
                    SystemAudioOutput.rememberMute(volume: output.volume)
                } else {
                    DebugLog.shared.record("audio mute failed")
                    audioOutput = nil
                }
                return
            }
            // 페이드 도중 앱이 끝나도 다음 실행이 원래 볼륨으로 되돌릴 수 있게 먼저 남긴다.
            SystemAudioOutput.rememberMute(volume: volume)
            let currentSession = session
            for step in 1...5 {
                DispatchQueue.main.asyncAfter(deadline: .now() + Double(step) * 0.025) { [weak self] in
                    guard let self, self.phase == .recording, self.session == currentSession,
                          self.audioOutput?.device == output.device else { return }
                    let level = volume * Float(5 - step) / 5
                    SystemAudioOutput.setVolume(level, on: output)
                    if step == 5 && SystemAudioOutput.setMuted(true, on: output) {
                        SystemAudioOutput.setVolume(volume, on: output)
                    } else if step == 5 {
                        DebugLog.shared.record("audio mute failed after fade")
                    }
                }
            }
            return
        }
        guard let state = runAppleScript("output muted of (get volume settings)") else {
            DebugLog.shared.record("audio mute skipped: state query failed")
            return
        }
        wasMuted = state == "true"
        if wasMuted == false {
            if runAppleScript("set volume output muted true") == nil {
                DebugLog.shared.record("audio mute failed")
                wasMuted = nil
            } else {
                SystemAudioOutput.rememberMute(volume: nil)
                DebugLog.shared.record("audio muted; previous state=unmuted")
            }
        } else {
            DebugLog.shared.record("audio already muted; preserving user state")
        }
    }

    private func restoreSystemAudio() {
        if let output = audioOutput {
            if let volume = output.volume { SystemAudioOutput.setVolume(volume, on: output) }
            if !output.wasMuted {
                for attempt in 1...3 {
                    if SystemAudioOutput.setMuted(false, on: output) {
                        SystemAudioOutput.forgetMute()
                        DebugLog.shared.record("audio restored attempt=\(attempt)")
                        audioRestoreTimer?.invalidate()
                        audioRestoreTimer = nil
                        audioOutput = nil
                        return
                    }
                    DebugLog.shared.record("audio restore failed attempt=\(attempt)")
                    if attempt < 3 { Thread.sleep(forTimeInterval: 0.2) }
                }
                scheduleAudioRestore()
                return
            }
            audioOutput = nil
        }
        if wasMuted == false {
            for attempt in 1...3 {
                if runAppleScript("set volume output muted false") != nil {
                    SystemAudioOutput.forgetMute()
                    DebugLog.shared.record("audio restored attempt=\(attempt)")
                    audioRestoreTimer?.invalidate()
                    audioRestoreTimer = nil
                    wasMuted = nil
                    return
                }
                DebugLog.shared.record("audio restore failed attempt=\(attempt)")
                if attempt < 3 { Thread.sleep(forTimeInterval: 0.2) }
            }
            scheduleAudioRestore()
            return
        }
        wasMuted = nil
    }

    private func scheduleAudioRestore() {
        if audioRestoreTimer == nil {
            audioRestoreTimer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
                self?.restoreSystemAudio()
            }
        }
    }

    @objc private func openLog(_ sender: Any?) {
        DebugLog.shared.record("log folder opened by user")
        NSWorkspace.shared.open(DebugLog.shared.directory)
    }

    @objc private func restart(_ sender: Any?) {
        // A supervisor such as a launchd KeepAlive job sets GIVOICE_KEEPALIVE.
        // Starting a second process here would leave two keyboard hooks alive,
        // so let the supervisor perform the relaunch when it owns this process.
        if ProcessInfo.processInfo.environment["GIVOICE_KEEPALIVE"] == "1" {
            DebugLog.shared.record("app restart requested through LaunchAgent")
            NSApp.terminate(nil)
            return
        }
        if let installOnRestart {
            installOnRestart()
            return
        }
        guard let executable = ProcessInfo.processInfo.arguments.first, !executable.isEmpty else {
            setStatus("재실행할 실행 파일을 찾을 수 없습니다")
            return
        }
        let relauncher = Process()
        relauncher.executableURL = URL(fileURLWithPath: "/bin/sh")
        // Relaunch after this instance releases its global keyboard hooks.
        relauncher.arguments = ["-c", "sleep 0.3; exec \"$1\"", "--", executable]
        do {
            try relauncher.run()
            DebugLog.shared.record("app restart requested")
            NSApp.terminate(nil)
        } catch {
            DebugLog.shared.record("app restart failed type=\(type(of: error))")
            setStatus("재실행 실패: \(error.localizedDescription)")
        }
    }

    @objc private func quit(_ sender: Any?) { NSApp.terminate(nil) }

    @objc private func showSettings(_ sender: Any?) {
        let dialog = SettingsDialog(settings: settings)
        guard let updated = dialog.present() else { return }
        do {
            try updated.save()
            settings = updated
            prepareRecordingCues()
            DebugLog.shared.setRetention(hours: updated.logRetentionHours)
            keyDown = false
            pressStartedRecordingAt = nil
            updateSubmitHotKeys()
            if phase == .recording {
                showActiveOverlay(.recording)
                recordingSecondsShown = nil
                updateRecordingElapsed()
            } else if phase == .transcribing {
                showActiveOverlay(.transcribing)
            }
            setStatus("설정 저장됨")
        } catch {
            setStatus("설정 저장 실패: \(error.localizedDescription)")
            return
        }
        guard !LoginItem.managedBySupervisor, dialog.launchAtLogin != LoginItem.isEnabled else { return }
        do {
            try LoginItem.set(dialog.launchAtLogin)
            DebugLog.shared.record("login startup \(dialog.launchAtLogin ? "enabled" : "disabled")")
        } catch {
            setStatus("로그인 시 자동 실행을 바꾸지 못했습니다: \(error.localizedDescription)")
        }
    }
}

// Discovery commands must exit before creating the app or loading preferences.
let arguments = Array(CommandLine.arguments.dropFirst())
if arguments == ["--config-path"] {
    print(Settings.configURL.path)
    exit(0)
}
if arguments == ["--help"] || arguments == ["-h"] {
    print("""
    Givoice voice input
      --config-path  Print preferences path; no GUI is started
    Offline settings guide: Givoice.app/Contents/Resources/readme.txt
    Quit before editing preferences; relaunch afterward.
    """)
    exit(0)
}

let application = NSApplication.shared
let delegate = GivoiceApp()
application.delegate = delegate
application.run()
