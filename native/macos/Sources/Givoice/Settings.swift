import Foundation
import GivoiceAudio

enum TranscriptionEngine: String, CaseIterable {
    case system, openai, elevenlabs, groq
    var title: String {
        switch self { case .system: return "시스템 제공"; case .openai: return "OpenAI"; case .elevenlabs: return "ElevenLabs"; case .groq: return "Groq" }
    }
    var provider: TranscriptionProvider? {
        switch self { case .system: return nil; case .openai: return .openAI; case .elevenlabs: return .elevenLabs; case .groq: return .groq }
    }
}

extension TranscriptionProvider {
    var code: String {
        switch self { case .openAI: return "openai"; case .elevenLabs: return "elevenlabs"; case .groq: return "groq" }
    }
}

struct Settings {
    var apiKey = ""
    var apiKeys: [String: String] = [:]
    // "auto" is retained only for older configuration files.
    var transcriptionEngine = "auto"
    var engine: TranscriptionEngine {
        TranscriptionEngine(rawValue: transcriptionEngine)
            ?? TranscriptionEngine(rawValue: TranscriptionProvider(apiKey: apiKey)?.code ?? "openai")!
    }
    var shortcut = "right_command"
    var shortcuts: [String] = []
    var recordingShortcuts: [String] {
        var result: [String] = []
        for value in shortcuts.isEmpty ? [shortcut] : shortcuts {
            let normalized = ["right_alt": "right_option", "left_alt": "left_option", "right_cmd": "right_command", "left_command": "left_cmd"][value] ?? value
            if !result.contains(normalized) { result.append(normalized) }
        }
        return result
    }
    var recordingTimeLimitMinutes = 30
    var logRetentionHours = Settings.defaultLogRetentionHours
    var commandSimilarity = 100
    var liveInput = "direct"
    var autoSend = true
    var language = "ko"
    var keyterms: [String] = []
    var replacements: [String] = []
    var noVerbatim = true
    var muteDuringRecording = true
    var recordingStartSoundVolume = 100
    var overlayPosition = "bottom_center"
    var openAIModel = "gpt-transcribe"
    var elevenLabsModel = "scribe_v3"
    var groqModel = "whisper-large-v3-turbo"

    static func supportsNoVerbatim(_ model: String) -> Bool {
        ["scribe_v3", "scribe_v2", "scribe_v2_medical", "scribe_v3_live", "scribe_v2_realtime"].contains(model)
    }

    static let defaultLogRetentionHours = 168
    static let logRetentionOptions = [1, 24, 168, 720]

    static let directory = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/givoice", isDirectory: true)
    static let configURL = directory.appendingPathComponent("config.toml")
    static let userURL = directory.appendingPathComponent("user_config.json")
    static let legacyUserURL = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/voice-stt/user_config.json")

    static func load() -> Settings {
        var result = Settings()
        try? FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        if !FileManager.default.fileExists(atPath: configURL.path),
           let example = Bundle.main.url(forResource: "config.toml", withExtension: "example"),
           let contents = try? String(contentsOf: example, encoding: .utf8) {
            let macDefaults = contents.replacingOccurrences(of: "shortcut = \"right_option\"",
                                                            with: "shortcut = \"right_command\"")
            try? macDefaults.write(to: configURL, atomically: true, encoding: .utf8)
        }
        if let contents = try? String(contentsOf: configURL, encoding: .utf8) {
            let values = parseTOML(contents)
            if let engine = values["transcription_engine"] as? String,
               engine == "auto" || TranscriptionEngine(rawValue: engine) != nil {
                result.transcriptionEngine = engine
            }
            result.shortcut = values["shortcut"] as? String ?? result.shortcut
            result.shortcuts = values["shortcuts"] as? [String] ?? []
            if result.shortcut == "right_cmd" { result.shortcut = "right_command" }
            result.shortcut = result.recordingShortcuts.first ?? result.shortcut
            if let limit = values["recording_time_limit_minutes"] as? Int,
               [10, 20, 30, 60].contains(limit) {
                result.recordingTimeLimitMinutes = limit
            }
            if let hours = values["log_retention_hours"] as? Int,
               logRetentionOptions.contains(hours) {
                result.logRetentionHours = hours
            }
            if let score = values["command_similarity"] as? Int, (1...100).contains(score) {
                result.commandSimilarity = score
            }
            if let mode = values["live_input"] as? String, ["auto", "direct", "bubble"].contains(mode) {
                result.liveInput = mode
            }
            result.autoSend = values["auto_send"] as? Bool ?? result.autoSend
            result.language = values["language"] as? String ?? result.language
            result.keyterms = values["keyterms"] as? [String] ?? result.keyterms
            result.replacements = values["replacements"] as? [String] ?? result.replacements
            result.noVerbatim = values["no_verbatim"] as? Bool ?? result.noVerbatim
            result.muteDuringRecording = values["mute_during_recording"] as? Bool ?? result.muteDuringRecording
            if let volume = values["recording_start_sound_volume"] as? Int {
                result.recordingStartSoundVolume = min(200, max(0, volume))
            } else if values["play_recording_start_sound"] as? Bool == false {
                result.recordingStartSoundVolume = 0
            }
            if let position = values["overlay_position"] as? String,
               OverlayPosition(rawValue: position) != nil {
                result.overlayPosition = position
            }
            result.openAIModel = values["openai_model"] as? String ?? result.openAIModel
            result.elevenLabsModel = values["elevenlabs_model"] as? String ?? result.elevenLabsModel
            result.groqModel = values["groq_model"] as? String ?? result.groqModel
        }
        if !FileManager.default.fileExists(atPath: userURL.path),
           FileManager.default.fileExists(atPath: legacyUserURL.path),
           let legacy = try? Data(contentsOf: legacyUserURL) {
            try? legacy.write(to: userURL, options: .atomic)
        }
        if let data = try? Data(contentsOf: userURL),
           let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
            result.apiKey = json["api_key"] as? String ?? ""
            result.apiKeys = json["api_keys"] as? [String: String] ?? [:]
        }
        if let provider = TranscriptionProvider(apiKey: result.apiKey), result.apiKeys[provider.code] == nil {
            result.apiKeys[provider.code] = result.apiKey
        }
        let environment = ProcessInfo.processInfo.environment
        let migrateSystem = result.transcriptionEngine == "system"
        if migrateSystem {
            result.transcriptionEngine = "auto"
            if TranscriptionProvider(apiKey: result.apiKey) == nil {
                result.apiKey = ["openai", "elevenlabs", "groq"]
                    .compactMap { result.apiKeys[$0] }.first { !$0.isEmpty } ?? ""
            }
        }
        if result.transcriptionEngine == "auto", result.apiKey.isEmpty {
            result.apiKey = environment["ELEVENLABS_API_KEY"] ?? environment["GROQ_API_KEY"] ?? environment["OPENAI_API_KEY"] ?? ""
        }
        if migrateSystem {
            result.transcriptionEngine = TranscriptionProvider(apiKey: result.apiKey)?.code ?? "openai"
        }
        if let provider = result.engine.provider {
            let name = provider == .openAI ? "OPENAI_API_KEY" : provider == .groq ? "GROQ_API_KEY" : "ELEVENLABS_API_KEY"
            result.apiKey = result.apiKeys[provider.code] ?? environment[name] ?? ""
        }
        return result
    }

    func save() throws {
        try FileManager.default.createDirectory(at: Self.directory, withIntermediateDirectories: true)
        let fields = [
            "transcription_engine = \(jsonString(transcriptionEngine))",
            "shortcut = \(jsonString(shortcut))",
            "shortcuts = [\(recordingShortcuts.map(jsonString).joined(separator: ", "))]",
            "recording_time_limit_minutes = \(recordingTimeLimitMinutes)",
            "log_retention_hours = \(logRetentionHours)",
            "command_similarity = \(commandSimilarity)",
            "live_input = \(jsonString(liveInput))",
            "auto_send = \(autoSend)",
            "language = \(jsonString(language))",
            "keyterms = [\(keyterms.map(jsonString).joined(separator: ", "))]",
            "replacements = [\(replacements.map(jsonString).joined(separator: ", "))]",
            "no_verbatim = \(noVerbatim)",
            "mute_during_recording = \(muteDuringRecording)",
            "recording_start_sound_volume = \(recordingStartSoundVolume)",
            "overlay_position = \(jsonString(overlayPosition))",
            "openai_model = \(jsonString(openAIModel))",
            "elevenlabs_model = \(jsonString(elevenLabsModel))",
            "groq_model = \(jsonString(groqModel))",
        ]
        let header = """
        # Givoice preferences / 에이전트 설정 안내
        # Offline guide: Givoice.app/Contents/Resources/readme.txt
        # Quit the app before external edits; relaunch afterward to apply them.
        # Saving in Settings does not reload external edits and rewrites this file.
        # Find this file by passing --config-path to the installed Givoice executable.
        # Use one top-level assignment per line; double-quoted strings and inline arrays.
        # API key: user_config.json in this directory (do not put it in this file).
        """
        var comments: [String: String] = [:]
        if let templateURL = Bundle.main.url(forResource: "config.toml", withExtension: "example"),
           let template = try? String(contentsOf: templateURL, encoding: .utf8) {
            var pending: [String] = []
            for line in template.components(separatedBy: .newlines) {
                if line.hasPrefix("#") {
                    pending.append(line)
                } else if let equal = line.firstIndex(of: "=") {
                    let key = line[..<equal].trimmingCharacters(in: .whitespaces)
                    comments[key] = pending.joined(separator: "\n")
                    pending.removeAll()
                } else {
                    pending.removeAll()
                }
            }
        }
        let annotated = fields.map { field -> String in
            let key = field.components(separatedBy: "=")[0].trimmingCharacters(in: .whitespaces)
            guard let comment = comments[key], !comment.isEmpty else { return field }
            return comment + "\n" + field
        }
        try (header + "\n\n" + annotated.joined(separator: "\n\n") + "\n")
            .write(to: Self.configURL, atomically: true, encoding: .utf8)
        var user = ((try? Data(contentsOf: Self.userURL))
            .flatMap { try? JSONSerialization.jsonObject(with: $0) as? [String: Any] }) ?? [:]
        user["api_key"] = apiKey
        var keys = apiKeys
        if let provider = engine.provider { keys[provider.code] = apiKey }
        user["api_keys"] = keys
        let data = try JSONSerialization.data(withJSONObject: user, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: Self.userURL, options: .atomic)
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: Self.userURL.path)
    }
}

extension Settings {
    struct Rule {
        let from: String
        let to: String
        let command: Bool

        var encoded: String { from + (command ? " ==> " : " => ") + to }

        init(from: String, to: String, command: Bool) {
            self.from = from.trimmingCharacters(in: .whitespacesAndNewlines)
            self.to = to.trimmingCharacters(in: .whitespacesAndNewlines)
            self.command = command
        }

        init?(_ line: String) {
            guard let range = line.range(of: "=>") ?? line.range(of: "->") else { return nil }
            let left = line[..<range.lowerBound]
            let command = left.hasSuffix("=") && line[range] == "=>"
            self.init(from: String(left.dropLast(command ? 1 : 0)),
                      to: String(line[range.upperBound...]), command: command)
            if from.isEmpty { return nil }
        }
    }

    func applyingReplacements(to text: String, complete: Bool = true) -> String {
        func key(_ value: String) -> String {
            value.filter { !".,!?;:…。，、！？；：‘’“”'\"「」『』（）()".contains($0) }
                .trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        }
        let rules = replacements.compactMap { Rule($0) }
        if complete && rules.contains(where: { $0.command }) {
            let spoken = key(text)
            var best: String?
            var score = Int32(commandSimilarity * 100 - 1)
            let units = spoken.unicodeScalars.prefix(129).map(\.value)
            for rule in rules where rule.command && !spoken.isEmpty {
                for alias in rule.from.split(separator: ",") {
                    let other = key(String(alias))
                    if other == spoken { return rule.to }
                    guard commandSimilarity < 100, units.count <= 128 else { continue }
                    let rhs = other.unicodeScalars.prefix(129).map(\.value)
                    let match = gv_similarity(units, Int32(units.count), rhs, Int32(rhs.count))
                    if match > score { score = match; best = rule.to }
                }
            }
            if let best { return best }
        }
        return rules.filter { !$0.command }.reduce(text) { result, rule in
            result.replacingOccurrences(of: rule.from, with: rule.to)
        }
    }
}

private func jsonString(_ value: String) -> String {
    let data = try! JSONEncoder().encode(value)
    return String(data: data, encoding: .utf8)!
}

private func parseTOML(_ source: String) -> [String: Any] {
    var values: [String: Any] = [:]
    for rawLine in source.components(separatedBy: .newlines) {
        guard let equal = rawLine.firstIndex(of: "=") else { continue }
        let key = rawLine[..<equal].trimmingCharacters(in: .whitespaces)
        if key.isEmpty || key.hasPrefix("#") || key.hasPrefix("[") { continue }
        let rawValue = String(rawLine[rawLine.index(after: equal)...])
        var value = ""
        var quoted = false
        var escaped = false
        for character in rawValue {
            if character == "#" && !quoted { break }
            value.append(character)
            if character == "\\" && quoted && !escaped {
                escaped = true
                continue
            }
            if character == "\"" && !escaped { quoted.toggle() }
            escaped = false
        }
        value = value.trimmingCharacters(in: .whitespaces)
        if value == "true" { values[key] = true }
        else if value == "false" { values[key] = false }
        else if let data = value.data(using: .utf8),
                let decoded = try? JSONSerialization.jsonObject(with: data, options: .fragmentsAllowed) {
            values[key] = decoded
        }
    }
    return values
}
