import AppKit
import AVFoundation
import Foundation
import Speech

final class SettingsDialog: NSObject, NSTextFieldDelegate {
    private static let elevenLabsAPIKeysURL = URL(string: "https://elevenlabs.io/app/developers/api-keys")!
    private static let openAIAPIKeysURL = URL(string: "https://platform.openai.com/api-keys")!
    private static let groqAPIKeysURL = URL(string: "https://console.groq.com/keys")!
    private let original: Settings
    private var selectedModels: [TranscriptionProvider: String]
    private var shownProvider: TranscriptionProvider?
    private var requestID = UUID()
    private var pasteboardChangeCount = NSPasteboard.general.changeCount
    private var apiKeys: [String: String]

    private let engine = NSPopUpButton()
    private let keyButton = NSButton()
    private let apiKey = NSTextField()
    private var keyDrafts: [String: String] = [:]
    private var currentKey: String {
        shownProvider.flatMap { keyDrafts[$0.code] ?? apiKeys[$0.code] } ?? ""
    }
    private let model = NSPopUpButton()
    private let refreshButton = NSButton()
    private let modelHint = NSTextField(labelWithString: "")
    private let language = NSPopUpButton()
    private let shortcut = NSPopUpButton(frame: .zero, pullsDown: true)
    private var selectedShortcuts: [String]
    private let recordingTimeLimit = NSPopUpButton()
    private let overlayPosition = NSPopUpButton()
    private let logRetention = NSPopUpButton()
    private let keyterms = NSTextView()
    private final class RuleList: NSView {
        override var isFlipped: Bool { true }
    }
    private let ruleList = RuleList()
    private var rows: [(kind: NSPopUpButton, left: NSTextField, right: NSTextField, remove: NSButton)] = []
    private var rules: [Settings.Rule] {
        rows.map { Settings.Rule(from: $0.left.stringValue, to: $0.right.stringValue,
                                 command: $0.kind.indexOfSelectedItem == 1) }
            .filter { !$0.from.isEmpty || !$0.to.isEmpty }
    }
    private let noVerbatim = NSButton(checkboxWithTitle: "군더더기 말 제거 (ElevenLabs)", target: nil, action: nil)
    private let mute = NSButton(checkboxWithTitle: "녹음 중 시스템 소리 음소거", target: nil, action: nil)
    private let recordingStartSoundVolume = NSSlider()
    private let recordingStartSoundValue = NSTextField(labelWithString: "100%")
    private var recordingStartSoundPreview: AVAudioPlayer?
    private let similarity = NSPopUpButton()
    private let liveInput = NSPopUpButton()
    private let modes = ["bubble", "auto", "direct"]
    private let autoSend = NSButton(checkboxWithTitle: "붙여넣은 뒤 Enter 입력", target: nil, action: nil)
    private let loginStart = NSButton(checkboxWithTitle: "로그인 시 자동 실행", target: nil, action: nil)
    /// 저장을 누른 순간의 로그인 시 자동 실행 선택. 설정 파일이 아니라 LoginItem에 반영한다.
    private(set) var launchAtLogin = LoginItem.isEnabled

    init(settings: Settings) {
        original = settings
        selectedShortcuts = settings.recordingShortcuts
        apiKeys = settings.apiKeys
        if let provider = settings.engine.provider { apiKeys[provider.code] = settings.apiKey }
        selectedModels = [.openAI: settings.openAIModel, .elevenLabs: settings.elevenLabsModel,
                          .groq: settings.groqModel]
        super.init()
    }

    func present() -> Settings? {
        let alert = NSAlert()
        alert.messageText = "Givoice 설정"
        alert.addButton(withTitle: "저장")
        alert.addButton(withTitle: "취소")
        alert.accessoryView = makeForm()
        NSApp.activate(ignoringOtherApps: true)
        refreshModels(nil)
        while true {
            guard alert.runModal() == .alertFirstButtonReturn else {
                requestID = UUID()
                return nil
            }
            if !rules.contains(where: { $0.from.isEmpty || $0.from.contains("=>") || ($0.command && $0.to.isEmpty) }) { break }
            alert.informativeText = "왼쪽 표현과 명령어의 입력 내용을 확인하세요."
        }
        requestID = UUID()
        if let provider = shownProvider, let selected = model.titleOfSelectedItem {
            selectedModels[provider] = selected
        }
        var updated = original
        updated.transcriptionEngine = selectedEngine.rawValue
        if shownProvider != nil { updated.apiKey = currentKey }
        updated.apiKeys = apiKeys.merging(keyDrafts) { _, draft in draft }
        updated.openAIModel = selectedModels[.openAI] ?? original.openAIModel
        updated.elevenLabsModel = selectedModels[.elevenLabs] ?? original.elevenLabsModel
        updated.groqModel = selectedModels[.groq] ?? original.groqModel
        updated.language = language.selectedItem?.representedObject as? String ?? original.language
        updated.shortcuts = selectedShortcuts
        updated.shortcut = selectedShortcuts.first ?? original.shortcut
        updated.recordingTimeLimitMinutes = Int(recordingTimeLimit.selectedItem?.representedObject as? String ?? "30") ?? 30
        updated.logRetentionHours = Int(logRetention.selectedItem?.representedObject as? String ?? "")
            ?? original.logRetentionHours
        updated.overlayPosition = overlayPosition.selectedItem?.representedObject as? String ?? original.overlayPosition
        updated.keyterms = keyterms.string.components(separatedBy: .newlines)
            .map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
        updated.replacements = rules.map { $0.encoded }
        updated.noVerbatim = noVerbatim.state == .on
        updated.muteDuringRecording = mute.state == .on
        updated.recordingStartSoundVolume = Int(recordingStartSoundVolume.doubleValue.rounded())
        updated.commandSimilarity = 100 - similarity.indexOfSelectedItem
        updated.liveInput = modes[liveInput.indexOfSelectedItem]
        updated.autoSend = autoSend.state == .on
        launchAtLogin = loginStart.state == .on
        return updated
    }

    @objc private func toggleShortcut(_ sender: NSMenuItem) {
        guard let code = sender.representedObject as? String else { return }
        if selectedShortcuts.contains(code) {
            guard selectedShortcuts.count > 1 else { return }
            selectedShortcuts.removeAll { $0 == code }
        } else { selectedShortcuts.append(code) }
        refreshShortcutMenu()
    }

    private func refreshShortcutMenu() {
        for item in shortcut.itemArray.dropFirst() {
            let code = item.representedObject as? String ?? ""
            item.state = selectedShortcuts.contains(code) ? .on : .off
        }
        let names = shortcut.itemArray.dropFirst().filter { $0.state == .on }.map { $0.title }
        shortcut.item(at: 0)?.title = names.joined(separator: ", ")
        shortcut.selectItem(at: 0)
    }

    private func layoutRows() {
        ruleList.setFrameSize(NSSize(width: 330, height: CGFloat(rows.count * 28)))
        for (index, row) in rows.enumerated() {
            let y = CGFloat(index * 28)
            row.kind.frame = NSRect(x: 0, y: y, width: 94, height: 26)
            row.left.frame = NSRect(x: 96, y: y, width: 102, height: 24)
            row.right.frame = NSRect(x: 202, y: y, width: 100, height: 24)
            row.remove.frame = NSRect(x: 302, y: y, width: 28, height: 24)
        }
    }

    private func appendRule(_ rule: Settings.Rule?) {
        let kind = NSPopUpButton()
        kind.addItems(withTitles: ["치환 단어", "명령어 치환"])
        kind.selectItem(at: rule?.command == true ? 1 : 0)
        let left = NSTextField(string: rule?.from ?? "")
        let right = NSTextField(string: rule?.to ?? "")
        left.placeholderString = "말할 표현"
        right.placeholderString = "입력할 내용"
        let remove = NSButton(title: "×", target: self, action: #selector(removeRule(_:)))
        remove.toolTip = "이 규칙 삭제"
        rows.append((kind, left, right, remove))
        for view in [kind as NSView, left, right, remove] { ruleList.addSubview(view) }
    }

    @objc private func addRule(_ sender: NSButton) {
        appendRule(nil)
        layoutRows()
        if let field = rows.last?.left {
            field.scrollToVisible(field.bounds)
            field.window?.makeFirstResponder(field)
        }
    }

    @objc private func removeRule(_ sender: NSButton) {
        guard let index = rows.firstIndex(where: { $0.remove === sender }) else { return }
        let row = rows.remove(at: index)
        for view in [row.kind as NSView, row.left, row.right, row.remove] { view.removeFromSuperview() }
        layoutRows()
    }

    private func makeForm() -> NSView {
        let tabs = NSTabView(frame: NSRect(x: 0, y: 0, width: 520, height: 380))
        var form = NSView()
        // Positions inside a tab are measured from its top.
        func page(_ title: String) -> NSView {
            let view = NSView(frame: NSRect(x: 0, y: 0, width: 494, height: 340))
            let item = NSTabViewItem()
            item.label = title
            item.view = view
            tabs.addTabViewItem(item)
            return view
        }
        func place(_ view: NSView, x: CGFloat = 133, top: CGFloat, width: CGFloat = 350, height: CGFloat = 26) {
            view.frame = NSRect(x: x, y: 340 - top - height, width: width, height: height)
            form.addSubview(view)
        }
        func addNote(_ text: String, top: CGFloat, height: CGFloat) {
            let note = NSTextField(wrappingLabelWithString: text)
            place(note, x: 8, top: top, width: 478, height: height)
        }
        func addButton(_ title: String, _ action: Selector, top: CGFloat) {
            place(NSButton(title: title, target: self, action: action), x: 8, top: top, width: 220, height: 30)
        }
        func addLabel(_ title: String, top: CGFloat, height: CGFloat = 24) {
            place(NSTextField(labelWithString: title), x: 8, top: top, width: 124, height: height)
        }
        func populate(_ picker: NSPopUpButton, options: [(String, String)], selected: String) {
            picker.removeAllItems()
            var items = options
            if !items.contains(where: { $0.0 == selected }) { items.insert((selected, selected), at: 0) }
            for (code, name) in items {
                picker.addItem(withTitle: name)
                picker.lastItem?.representedObject = code
            }
            if let index = items.firstIndex(where: { $0.0 == selected }) {
                picker.selectItem(at: index)
            }
        }

        form = page("API 키·모델")
        addLabel("음성 인식 엔진", top: 14)
        populate(engine, options: TranscriptionEngine.allCases.filter { $0 != .system }.map { ($0.rawValue, $0.title) }, selected: original.engine.rawValue)
        place(engine, top: 12)
        engine.target = self
        engine.action = #selector(engineChanged(_:))
        addLabel("API 키", top: 48)
        apiKey.font = .monospacedSystemFont(ofSize: 11, weight: .regular)
        apiKey.cell?.wraps = true
        apiKey.cell?.lineBreakMode = .byCharWrapping
        apiKey.delegate = self
        place(apiKey, top: 46, width: 255, height: 96)
        keyButton.title = "키 생성 ↗"
        keyButton.target = self
        keyButton.action = #selector(openEngineSettings(_:))
        place(keyButton, x: 393, top: 46, width: 90)

        addLabel("전사 모델", top: 154)
        place(model, top: 152, width: 255)
        model.target = self
        model.action = #selector(modelSelectionChanged(_:))
        refreshButton.title = "새로고침"
        refreshButton.target = self
        refreshButton.action = #selector(refreshModels(_:))
        place(refreshButton, x: 393, top: 152, width: 90)
        modelHint.font = .systemFont(ofSize: 11)
        modelHint.textColor = .secondaryLabelColor
        place(modelHint, top: 180, height: 18)

        addLabel("인식 언어", top: 204)
        let languageCodes = "af ar hy az be bs bg ca zh hr cs da nl en et fi fr gl de el he hi hu id it ja kn kk ko lv lt mk ms mr mi ne no fa pl pt ro ru sr sk sl es sw sv tl ta th tr uk ur vi cy"
            .split(separator: " ").map(String.init)
        let languageOptions = languageCodes.map { code in
            (code, Locale.current.localizedString(forLanguageCode: code) ?? code)
        }.sorted { $0.1.localizedStandardCompare($1.1) == .orderedAscending }
        populate(language, options: languageOptions, selected: original.language)
        place(language, top: 202)
        language.target = self
        language.action = #selector(languageChanged(_:))
        noVerbatim.state = original.noVerbatim ? .on : .off
        place(noVerbatim, top: 238)
        addNote("API 키는 이 컴퓨터의 사용자 설정에만 저장됩니다.", top: 306, height: 20)

        form = page("권한")
        addNote("마이크 권한은 녹음에, 손쉬운 사용 권한은 단축키 감지와 자동 입력에 필요합니다. "
                + "바꾼 권한은 앱을 다시 실행해야 적용될 수 있습니다.", top: 14, height: 52)
        addButton("마이크 권한 설정 열기", #selector(openMicrophonePrivacy(_:)), top: 80)
        addButton("손쉬운 사용 권한 설정 열기", #selector(openAccessibilityPrivacy(_:)), top: 118)

        form = page("입력")
        addLabel("녹음 단축키", top: 14)
        let shortcuts = [
            ("right_option", "오른쪽 Option (⌥)"), ("left_option", "왼쪽 Option (⌥)"),
            ("right_command", "오른쪽 Command (⌘)"), ("left_cmd", "왼쪽 Command (⌘)"),
            ("right_ctrl", "오른쪽 Control (⌃)"), ("left_ctrl", "왼쪽 Control (⌃)"),
            ("right_shift", "오른쪽 Shift (⇧)"), ("left_shift", "왼쪽 Shift (⇧)"),
        ]
        shortcut.addItem(withTitle: "")
        for (code, title) in shortcuts + [("f8", "F8"), ("f9", "F9")] {
            shortcut.addItem(withTitle: title)
            let item = shortcut.lastItem!
            item.representedObject = code
            item.target = self
            item.action = #selector(toggleShortcut(_:))
        }
        refreshShortcutMenu()
        place(shortcut, top: 12)
        addLabel("녹음 시간 제한", top: 52)
        populate(recordingTimeLimit, options: [
            ("10", "10분"), ("20", "20분"), ("30", "30분"), ("60", "60분"),
        ], selected: String(original.recordingTimeLimitMinutes))
        place(recordingTimeLimit, top: 50, width: 110)
        addLabel("녹음 위젯 위치", top: 90)
        populate(overlayPosition,
                 options: OverlayPosition.allCases.map { ($0.rawValue, $0.title) },
                 selected: original.overlayPosition)
        place(overlayPosition, top: 88)
        addLabel("녹음 효과음", top: 128)
        recordingStartSoundVolume.minValue = 0
        recordingStartSoundVolume.maxValue = 200
        recordingStartSoundVolume.doubleValue = Double(original.recordingStartSoundVolume)
        recordingStartSoundVolume.target = self
        recordingStartSoundVolume.action = #selector(recordingStartSoundVolumeChanged(_:))
        recordingStartSoundVolume.isContinuous = true
        place(recordingStartSoundVolume, top: 126, width: 280)
        recordingStartSoundValue.stringValue = "\(original.recordingStartSoundVolume)%"
        place(recordingStartSoundValue, x: 423, top: 128, width: 60, height: 22)
        mute.state = original.muteDuringRecording ? .on : .off
        place(mute, top: 168)
        autoSend.state = original.autoSend ? .on : .off
        place(autoSend, top: 200)
        loginStart.state = LoginItem.isEnabled || LoginItem.managedBySupervisor ? .on : .off
        if LoginItem.managedBySupervisor {
            loginStart.isEnabled = false
            loginStart.toolTip = "개발용 LaunchAgent가 로그인 실행을 관리합니다"
        }
        place(loginStart, top: 232)
        addLabel("실시간 입력", top: 268)
        liveInput.addItems(withTitles: ["항상 버블로 표시", "커서 입력이 안 될 때 버블로 표시", "가능할 때만 커서에 입력"])
        liveInput.selectItem(at: modes.firstIndex(of: original.liveInput) ?? 2)
        place(liveInput, top: 266)

        form = page("단어·치환")
        addLabel("선호 단어\n인식 힌트", top: 16, height: 40)
        let words = NSScrollView()
        words.hasVerticalScroller = true
        words.borderType = .bezelBorder
        keyterms.frame = NSRect(x: 0, y: 0, width: 350, height: 90)
        keyterms.isVerticallyResizable = true
        keyterms.autoresizingMask = [.width]
        keyterms.string = original.keyterms.joined(separator: "\n")
        keyterms.isRichText = false
        words.documentView = keyterms
        place(words, top: 14, height: 94)
        addLabel("단어 및 명령어", top: 122)
        let scroll = NSScrollView()
        scroll.hasVerticalScroller = true
        scroll.borderType = .bezelBorder
        for rule in original.replacements.compactMap({ Settings.Rule($0) }) { appendRule(rule) }
        if rows.isEmpty { appendRule(nil) }
        layoutRows()
        scroll.documentView = ruleList
        place(scroll, top: 120, height: 170)
        let add = NSButton(title: "+ 추가", target: self, action: #selector(addRule(_:)))
        let help = NSButton(title: "사용법", target: self, action: #selector(showReplacementHelp(_:)))
        for (index, button) in [add, help].enumerated() {
            button.isBordered = false
            button.contentTintColor = .linkColor
            place(button, x: index == 0 ? 133 : 199, top: 298, width: 60, height: 24)
        }

        let similarityLabel = NSTextField(labelWithString: "명령어 유사도")
        place(similarityLabel, x: 282, top: 301, width: 100)
        similarity.addItems(withTitles: (1...100).reversed().map { "\($0)%" })
        similarity.selectItem(at: 100 - original.commandSimilarity)
        place(similarity, x: 384, top: 296, width: 96)

        form = page("오류 신고")
        addNote("문제 상황을 적어 support@gitools.net 으로 보내 주세요. 필요하면 로그 폴더의 debug.log를 "
                + "첨부하세요. 녹음 파일에는 목소리가 담겨 있습니다.", top: 14, height: 52)
        addButton("메일 작성", #selector(composeReport(_:)), top: 80)
        addButton("로그·녹음 폴더 열기", #selector(openLogFolder(_:)), top: 118)
        addLabel("로그·녹음 보존", top: 166)
        populate(logRetention, options: [
            ("1", "1시간"), ("24", "1일"), ("168", "7일"), ("720", "30일"),
        ], selected: String(original.logRetentionHours))
        place(logRetention, top: 164, width: 130)

        updateProvider()
        return tabs
    }

    @objc private func openMicrophonePrivacy(_ sender: Any?) {
        NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone")!)
    }

    @objc private func openAccessibilityPrivacy(_ sender: Any?) {
        NSWorkspace.shared.open(URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility")!)
    }

    @objc private func composeReport(_ sender: Any?) {
        NSWorkspace.shared.open(URL(string: "mailto:support@gitools.net?subject=%5Bgivoice%20macos%5D%20report")!)
    }

    @objc private func openLogFolder(_ sender: Any?) {
        NSWorkspace.shared.open(Settings.directory.appendingPathComponent("logs"))
    }

    @objc private func recordingStartSoundVolumeChanged(_ sender: NSSlider) {
        let volume = Int(sender.doubleValue.rounded())
        recordingStartSoundValue.stringValue = "\(volume)%"
        // 드래그 중에는 숫자만 바꾸고, 손을 떼거나 키보드로 한 칸 옮겼을 때 그 볼륨으로 들려준다.
        guard let event = NSApp.currentEvent, event.type == .leftMouseUp || event.type == .keyDown else { return }
        recordingStartSoundPreview?.stop()
        recordingStartSoundPreview = volume > 0 ? RecordingCue.start.make(volume: volume) : nil
        recordingStartSoundPreview?.play()
    }

    static func maskedAPIKey(_ key: String) -> String {
        guard key.count > 20 else { return String(repeating: "*", count: key.count) }
        return String(key.prefix(10)) + String(repeating: "*", count: key.count - 20)
            + String(key.suffix(10))
    }

    static func keyPresentation(saved: String, draft: String?) -> (text: String, placeholder: String) {
        let hint = draft == nil && !saved.isEmpty ? maskedAPIKey(saved) : "선택한 서비스의 API 키"
        return (draft ?? "", hint)
    }

    private func updateProvider() {
        let provider = selectedEngine.provider
        if provider != shownProvider {
            if let shownProvider, let selected = model.titleOfSelectedItem {
                selectedModels[shownProvider] = selected
            }
            shownProvider = provider
            // Only unsaved replacements belong in the editor or its undo history.
            let key = Self.keyPresentation(saved: provider.flatMap { apiKeys[$0.code] } ?? "",
                                           draft: provider.flatMap { keyDrafts[$0.code] })
            apiKey.stringValue = key.text
            apiKey.placeholderString = provider == nil ? "API 키 필요 없음" : key.placeholder
            model.removeAllItems()
            if let provider, let selected = selectedModels[provider] {
                model.addItem(withTitle: selected)
                if provider == .elevenLabs {
                    model.addItems(withTitles: ModelCatalog.scribeModels.filter { $0 != selected })
                }
                model.addItems(withTitles: provider.liveModels.filter { $0 != selected })
                model.selectItem(at: 0)
            }
        }
        apiKey.isEnabled = provider != nil
        keyButton.title = provider == nil ? "시스템 설정" : "키 생성 ↗"
        model.isEnabled = provider != nil
        refreshButton.isEnabled = true
        refreshButton.title = provider == nil ? "설정 안내" : "새로고침"
        updateModelControls()
    }

    private var selectedEngine: TranscriptionEngine {
        TranscriptionEngine(rawValue: engine.selectedItem?.representedObject as? String ?? "") ?? original.engine
    }

    private var selectedLanguage: String {
        language.selectedItem?.representedObject as? String ?? original.language
    }

    @objc private func engineChanged(_ sender: Any?) {
        requestID = UUID()
        updateProvider()
        refreshModels(nil)
    }

    @objc private func languageChanged(_ sender: Any?) {
        if selectedEngine == .system { updateSystemStatus() }
    }

    private func updateSystemStatus() {
        let problem = SystemSpeech.problem(language: selectedLanguage, checkMicrophone: true)
        modelHint.stringValue = problem == nil ? SystemSpeech.status(language: selectedLanguage) : "사용 준비 필요 · 설정 안내를 눌러 확인하세요"
        modelHint.toolTip = SystemSpeech.status(language: selectedLanguage)
        modelHint.textColor = problem == nil ? .secondaryLabelColor : .systemRed
    }

    private func updateModelControls() {
        let selected = model.titleOfSelectedItem ?? ""
        liveInput.isEnabled = shownProvider?.liveModels.contains(selected) == true
        noVerbatim.isEnabled = shownProvider == .elevenLabs
            && Settings.supportsNoVerbatim(selected)
    }

    @objc private func modelSelectionChanged(_ sender: Any?) {
        if let shownProvider, let selected = model.titleOfSelectedItem {
            selectedModels[shownProvider] = selected
            let notice = "실시간 전사 · 입력 탭에서 표시 방식을 선택하세요"
            if shownProvider.liveModels.contains(selected) {
                modelHint.stringValue = notice
            } else if modelHint.stringValue == notice {
                modelHint.stringValue = ""
            }
        }
        updateModelControls()
    }

    @objc private func refreshModels(_ sender: Any?) {
        let key = currentKey
        let preserveCurrentModel = sender == nil
        updateProvider()
        if selectedEngine == .system {
            updateSystemStatus()
            if sender != nil {
                if SFSpeechRecognizer.authorizationStatus() == .notDetermined
                    || AVCaptureDevice.authorizationStatus(for: .audio) == .notDetermined {
                    SystemSpeech.requestPermissions { [weak self] in self?.updateSystemStatus() }
                } else {
                    let alert = NSAlert()
                    alert.messageText = "시스템 음성 인식"
                    alert.informativeText = SystemSpeech.status(language: selectedLanguage)
                    alert.addButton(withTitle: "확인")
                    alert.runModal()
                }
            }
            return
        }
        modelHint.toolTip = nil
        guard let provider = selectedEngine.provider, TranscriptionProvider(apiKey: key) == provider else {
            modelHint.stringValue = "선택한 엔진의 API 키를 입력해 주세요."
            modelHint.textColor = .secondaryLabelColor
            return
        }
        let request = UUID()
        requestID = request
        modelHint.stringValue = "사용 가능한 전사 모델을 불러오는 중…"
        modelHint.textColor = .secondaryLabelColor
        refreshButton.isEnabled = false
        ModelCatalog.fetch(apiKey: key, provider: provider) { [weak self] result in
            guard let self, self.requestID == request,
                  self.currentKey == key else { return }
            self.refreshButton.isEnabled = true
            switch result {
            case .success(let models):
                let previous = self.model.titleOfSelectedItem
                // The catalog lists file models; realtime ones are added here.
                var displayedModels = models.filter { !provider.liveModels.contains($0) } + provider.liveModels
                if preserveCurrentModel, let previous, !displayedModels.contains(previous) {
                    displayedModels.insert(previous, at: 0)
                }
                self.model.removeAllItems()
                self.model.addItems(withTitles: displayedModels)
                if let previous, displayedModels.contains(previous) { self.model.selectItem(withTitle: previous) }
                else { self.model.selectItem(at: 0) }
                self.modelHint.stringValue = "전사 모델 \(displayedModels.count)개"
                self.modelHint.textColor = .secondaryLabelColor
                self.modelSelectionChanged(nil)
            case .failure(let error):
                self.modelHint.stringValue = error.localizedDescription
                self.modelHint.textColor = .systemRed
            }
        }
    }

    func controlTextDidChange(_ notification: Notification) {
        guard notification.object as? NSTextField === apiKey, let provider = shownProvider else { return }
        keyDrafts[provider.code] = apiKey.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        apiKey.placeholderString = "선택한 서비스의 API 키"
        requestID = UUID()
        updateProvider()
        modelHint.stringValue = "API 키 변경 후 새로고침을 눌러 주세요."
        modelHint.textColor = .secondaryLabelColor
        let currentChangeCount = NSPasteboard.general.changeCount
        if currentChangeCount != pasteboardChangeCount {
            pasteboardChangeCount = currentChangeCount
            DispatchQueue.main.async { [weak self] in self?.refreshModels(nil) }
        }
    }

    func controlTextDidEndEditing(_ notification: Notification) {
        guard notification.object as? NSTextField === apiKey else { return }
        refreshModels(nil)
    }

    @objc private func showReplacementHelp(_ sender: Any?) {
        let alert = NSAlert()
        alert.messageText = "단어 및 치환 사용법"
        alert.informativeText = Self.replacementHelp
        alert.addButton(withTitle: "닫기")
        alert.runModal()
    }

    private static let replacementHelp = """
        선호 단어 · 사람 이름이나 제품명을 한 줄에 하나씩 적으세요.
        인식 서비스에 힌트로 보내며 표기가 보장되지는 않습니다.

        치환 단어 · 문장 안에서도 왼쪽 단어를 오른쪽 표기로 바꿉니다.
        예를 들어 지보이스를 Givoice로 등록하면 지보이스 실행도 Givoice 실행으로 바뀝니다.
        대소문자를 구분하고 등록 순서대로 적용합니다. 오른쪽을 비우면 해당 단어를 지웁니다.

        명령어 치환 · 발화 전체를 비교합니다. 기본 100%는 정확히 일치해야 합니다.
        왼쪽에 클리어, clear를 쓰고 오른쪽에 /clear를 쓰세요.
        유사도를 낮추면 오타도 허용합니다. 한글은 자모로 비교합니다.
        왼쪽의 여러 표현은 쉼표로 구분합니다. 대소문자와 문장부호는 무시합니다.
        가장 비슷한 명령어를 적용하고 동점이면 먼저 등록한 것을 씁니다.

        ■ 키 입력 넣기

        바꿀 말에 대괄호로 키 이름을 적으면, 그 자리에서 실제로 그 키를 누릅니다.

            전송해줘 => [enter]
            검색창 => [cmd+k]
            목록으로 => 첫째[enter]둘째[enter]셋째

        쓸 수 있는 키
            \(KeyToken.keyNames)

        조합키
            cmd, ctrl, alt, shift 를 +로 이어 씁니다. 예) [cmd+shift+p]

        • 대소문자와 공백은 따지지 않습니다. [Cmd + K], [cmd-k], [Page Up] 모두 됩니다.
        • a~z, 0~9은 조합키와 같이 쓸 때만 키로 봅니다. [k]는 그냥 글자로 붙습니다.
        • 모르는 이름이면 키로 보지 않고 대괄호째 그대로 붙여넣습니다.
        • 키를 섞으면 조각마다 잠깐 기다렸다 이어서 붙이므로, 길면 조금 느립니다.
        """

    @objc private func openEngineSettings(_ sender: Any?) {
        let url: URL
        switch selectedEngine {
        case .system:
            let path: String
            if SFSpeechRecognizer.authorizationStatus() == .denied {
                path = "x-apple.systempreferences:com.apple.preference.security?Privacy_SpeechRecognition"
            } else if AVCaptureDevice.authorizationStatus(for: .audio) == .denied {
                path = "x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone"
            } else { path = "x-apple.systempreferences:com.apple.Keyboard-Settings.extension" }
            url = URL(string: path)!
        case .openai: url = Self.openAIAPIKeysURL
        case .elevenlabs: url = Self.elevenLabsAPIKeysURL
        case .groq: url = Self.groqAPIKeysURL
        }
        NSWorkspace.shared.open(url)
    }
}
