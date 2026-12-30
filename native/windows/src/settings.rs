use serde::{Deserialize, Deserializer, Serialize};
use std::{env, fs, io, path::PathBuf};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Provider {
    OpenAi,
    ElevenLabs,
    Groq,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Engine {
    #[default]
    Auto,
    System,
    OpenAi,
    ElevenLabs,
    Groq,
}

impl Engine {
    pub fn provider(self, key: &str) -> Option<Provider> {
        match self {
            Self::Auto => Provider::from_api_key(key),
            Self::System => None,
            Self::OpenAi => Some(Provider::OpenAi),
            Self::ElevenLabs => Some(Provider::ElevenLabs),
            Self::Groq => Some(Provider::Groq),
        }
    }
}

impl Provider {
    pub fn code(self) -> &'static str {
        match self {
            Self::OpenAi => "openai",
            Self::ElevenLabs => "elevenlabs",
            Self::Groq => "groq",
        }
    }
    pub fn from_api_key(key: &str) -> Option<Self> {
        if key.starts_with("sk-") {
            Some(Self::OpenAi)
        } else if key.starts_with("sk_") {
            Some(Self::ElevenLabs)
        } else if key.starts_with("gsk_") {
            Some(Self::Groq)
        } else {
            None
        }
    }

    pub fn openai_compatible(self) -> bool {
        matches!(self, Self::OpenAi | Self::Groq)
    }
}

#[derive(Clone, Debug, Serialize, Deserialize)]
#[serde(default)]
pub struct Settings {
    pub transcription_engine: Engine,
    pub shortcut: String,
    pub shortcuts: Vec<String>,
    #[serde(
        default = "default_recording_limit",
        deserialize_with = "deserialize_recording_limit"
    )]
    pub recording_time_limit_minutes: u16,
    #[serde(
        default = "default_log_retention",
        deserialize_with = "deserialize_log_retention"
    )]
    pub log_retention_hours: u32,
    pub command_similarity: u8,
    pub live_input: String,
    pub auto_send: bool,
    pub language: String,
    pub keyterms: Vec<String>,
    pub replacements: Vec<String>,
    pub no_verbatim: bool,
    pub mute_during_recording: bool,
    pub recording_start_sound_volume: u16,
    pub overlay_position: String,
    #[serde(rename = "play_recording_start_sound", skip_serializing)]
    pub legacy_play_recording_start_sound: Option<bool>,
    pub openai_model: String,
    pub elevenlabs_model: String,
    pub groq_model: String,
    #[serde(skip)]
    pub api_key: String,
    #[serde(skip)]
    pub api_keys: std::collections::HashMap<String, String>,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            transcription_engine: Engine::Auto,
            shortcut: "right_option".into(),
            shortcuts: Vec::new(),
            recording_time_limit_minutes: default_recording_limit(),
            log_retention_hours: default_log_retention(),
            command_similarity: 100,
            live_input: "direct".into(),
            auto_send: true,
            language: "ko".into(),
            keyterms: Vec::new(),
            replacements: Vec::new(),
            no_verbatim: true,
            mute_during_recording: true,
            recording_start_sound_volume: 100,
            overlay_position: crate::overlay::DEFAULT_POSITION.into(),
            legacy_play_recording_start_sound: None,
            openai_model: "gpt-transcribe".into(),
            elevenlabs_model: "scribe_v3".into(),
            groq_model: "whisper-large-v3-turbo".into(),
            api_key: String::new(),
            api_keys: Default::default(),
        }
    }
}

pub fn directory() -> PathBuf {
    env::var_os("APPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(|| env::current_dir().unwrap_or_default())
        .join("givoice")
}

impl Settings {
    pub fn supports_no_verbatim(model: &str) -> bool {
        matches!(model, "scribe_v3" | "scribe_v2" | "scribe_v2_medical" | "scribe_v3_live" | "scribe_v2_realtime")
    }

    pub fn recording_shortcuts(&self) -> Vec<String> {
        if self.shortcuts.is_empty() { vec![self.shortcut.clone()] } else { self.shortcuts.clone() }
    }

    pub fn load() -> Self {
        // The portable EXE has no installer to copy the offline guide. Do not
        // overwrite an existing readme or let a read-only directory prevent the
        // app from starting.
        if let Ok(executable) = givoice_updater::launcher() {
            if let Some(parent) = executable.parent() {
                // The standalone EXE carries its statically linked audio notices.
                if let Ok(mut file) = fs::OpenOptions::new().write(true).create_new(true)
                    .open(parent.join("audio-licenses.txt"))
                {
                    use io::Write;
                    let _ = file.write_all(include_bytes!("../../shared/audio/THIRD_PARTY_NOTICES.txt"));
                }
                if let Ok(mut file) = fs::OpenOptions::new()
                    .write(true)
                    .create_new(true)
                    .open(parent.join("readme.txt"))
                {
                    use io::Write;
                    let _ = file.write_all(include_bytes!("../../../docs/readme.txt"));
                }
            }
        }
        let directory = directory();
        let mut value = fs::read_to_string(directory.join("config.toml"))
            .ok()
            .and_then(|text| Self::from_config(&text))
            .unwrap_or_default();
        if !directory.join("config.toml").exists() {
            // Create an annotated preferences file without persisting API keys.
            let _ = value.save_config();
        }
        if let Ok(text) = fs::read_to_string(directory.join("user_config.json")) {
            if let Ok(json) = serde_json::from_str::<serde_json::Value>(&text) {
                value.api_key = json
                    .get("api_key")
                    .and_then(|v| v.as_str())
                    .unwrap_or("")
                    .into();
                value.api_keys = json
                    .get("api_keys")
                    .cloned()
                    .and_then(|keys| serde_json::from_value(keys).ok())
                    .unwrap_or_default();
            }
        }
        value.resolve_api_key(|name| env::var(name).ok());
        value
    }

    fn resolve_api_key(&mut self, environment: impl Fn(&str) -> Option<String>) {
        let migrate_system = self.transcription_engine == Engine::System;
        if migrate_system {
            self.transcription_engine = Engine::Auto;
            if Provider::from_api_key(&self.api_key).is_none() {
                self.api_key = ["openai", "elevenlabs", "groq"]
                    .iter()
                    .find_map(|name| self.api_keys.get(*name).filter(|key| !key.is_empty()))
                    .cloned()
                    .unwrap_or_default();
            }
        }
        if let Some(provider) = Provider::from_api_key(&self.api_key) {
            self.api_keys
                .entry(provider.code().into())
                .or_insert(self.api_key.clone());
        }
        if self.transcription_engine == Engine::Auto && self.api_key.is_empty() {
            self.api_key = ["ELEVENLABS_API_KEY", "GROQ_API_KEY", "OPENAI_API_KEY"]
                .iter()
                .find_map(|name| environment(name).filter(|key| !key.is_empty()))
                .unwrap_or_default();
        }
        if migrate_system {
            self.transcription_engine = match self.provider() {
                Some(Provider::ElevenLabs) => Engine::ElevenLabs,
                Some(Provider::Groq) => Engine::Groq,
                _ => Engine::OpenAi,
            };
        }
        if let Some(provider) = self.provider() {
            let name = match provider {
                Provider::OpenAi => "OPENAI_API_KEY",
                Provider::ElevenLabs => "ELEVENLABS_API_KEY",
                Provider::Groq => "GROQ_API_KEY",
            };
            self.api_key = self
                .api_keys
                .get(provider.code())
                .cloned()
                .or_else(|| environment(name))
                .unwrap_or_default();
        }
    }

    fn config_text(&self) -> io::Result<String> {
        let config = toml::to_string_pretty(self).map_err(io::Error::other)?;
        let header = concat!(
            "# Givoice preferences / 에이전트 설정 안내\n",
            "# Offline guide: readme.txt beside the installed Givoice.exe\n",
            "# Quit the app before external edits; relaunch afterward to apply them.\n",
            "# Saving in Settings does not reload external edits and rewrites this file.\n",
            "# Find this file with Givoice.exe --config-path.\n",
            "# Use one top-level assignment per line; double-quoted strings and inline arrays.\n",
            "# API key: user_config.json in this directory (do not put it in this file).\n",
            "\n",
        );
        let template = include_str!("../../../config.toml.example");
        let mut comments = std::collections::HashMap::new();
        let mut pending = Vec::new();
        for line in template.lines() {
            if line.starts_with('#') {
                pending.push(line);
            } else if let Some((key, _)) = line.split_once('=') {
                comments.insert(key.trim(), pending.join("\n"));
                pending.clear();
            } else {
                pending.clear();
            }
        }
        let mut annotated = String::from(header);
        for line in config.lines() {
            if let Some((key, _)) = line.split_once('=') {
                if let Some(comment) = comments.get(key.trim()) {
                    annotated.push_str(comment);
                    annotated.push('\n');
                }
            }
            annotated.push_str(line);
            annotated.push('\n');
        }
        Ok(annotated)
    }

    fn save_config(&self) -> io::Result<()> {
        let directory = directory();
        fs::create_dir_all(&directory)?;
        fs::write(directory.join("config.toml"), self.config_text()?)
    }

    pub fn save(&self) -> io::Result<()> {
        self.save_config()?;
        let directory = directory();
        let mut user = fs::read_to_string(directory.join("user_config.json"))
            .ok()
            .and_then(|text| serde_json::from_str::<serde_json::Value>(&text).ok())
            .filter(|json| json.is_object())
            .unwrap_or_else(|| serde_json::json!({}));
        user["api_key"] = serde_json::json!(self.api_key);
        let mut keys = self.api_keys.clone();
        if let Some(provider) = self.provider() {
            keys.insert(provider.code().into(), self.api_key.clone());
        }
        user["api_keys"] = serde_json::json!(keys);
        fs::write(
            directory.join("user_config.json"),
            serde_json::to_vec_pretty(&user).map_err(io::Error::other)?,
        )?;
        Ok(())
    }

    pub fn provider(&self) -> Option<Provider> {
        self.transcription_engine.provider(&self.api_key)
    }

    /// The selected model, when it transcribes while recording.
    pub fn live_model(&self) -> Option<&str> {
        match self.provider()? {
            Provider::OpenAi if self.openai_model == givoice_realtime::OPENAI => Some(&self.openai_model),
            Provider::ElevenLabs if givoice_realtime::SCRIBE.contains(&self.elevenlabs_model.as_str()) =>
                Some(&self.elevenlabs_model),
            _ => None,
        }
    }

    /// Models for sending the finished recording when the realtime session fails.
    pub fn use_file_models(&mut self) {
        if self.openai_model == givoice_realtime::OPENAI {
            self.openai_model = "gpt-4o-mini-transcribe".into();
        }
        if givoice_realtime::SCRIBE.contains(&self.elevenlabs_model.as_str()) {
            self.elevenlabs_model = "scribe_v3".into();
        }
    }

    pub fn apply_replacements(&self, text: &str) -> String {
        self.replace_text(text, true)
    }

    /// Whole-utterance commands only apply once the utterance is complete.
    pub fn replace_text(&self, text: &str, complete: bool) -> String {
        fn key(value: &str) -> String {
            value.chars().filter(|c| !".,!?;:…。，、！？；：‘’“”'\"「」『』（）()".contains(*c))
                .collect::<String>().trim().to_lowercase()
        }
        let rules = self.replacements.iter().filter_map(|line| Rule::parse(line));
        if complete && rules.clone().any(|rule| rule.command) {
            let spoken = key(text);
            unsafe extern "C" {
                fn gv_command_score(left: *const u32, l: i32, right: *const u32, r: i32) -> i32;
            }
            let units = |s: &str| s.chars().take(129).map(u32::from).collect::<Vec<_>>();
            let left = units(&spoken);
            let mut score = i32::from(self.command_similarity) * 100 - 1;
            let mut best = None;
            for rule in rules.clone().filter(|rule| rule.command && !spoken.is_empty()) {
                for alias in rule.from.split(',') {
                    let other = key(alias);
                    if other == spoken { return rule.to; }
                    if self.command_similarity == 100 || left.len() > 128 { continue; }
                    let right = units(&other);
                    // Both slices live through this call and their lengths fit i32.
                    let similarity = unsafe {
                        gv_command_score(left.as_ptr(), left.len() as i32, right.as_ptr(), right.len() as i32)
                    };
                    if similarity > score {
                        score = similarity;
                        best = Some(rule.to.clone());
                    }
                }
            }
            if let Some(output) = best { return output; }
        }
        rules.filter(|rule| !rule.command).fold(text.to_owned(), |result, rule| {
            result.replace(&rule.from, &rule.to)
        })
    }

    fn from_config(text: &str) -> Option<Self> {
        let mut value = toml::from_str::<Self>(text).ok()?;
        if !(1..=100).contains(&value.command_similarity) { value.command_similarity = 100; }
        if !matches!(value.live_input.as_str(), "auto" | "bubble") { value.live_input = "direct".into(); }
        let has_volume = toml::from_str::<toml::Table>(text)
            .ok()?
            .contains_key("recording_start_sound_volume");
        if !has_volume && value.legacy_play_recording_start_sound == Some(false) {
            value.recording_start_sound_volume = 0;
        }
        value.recording_start_sound_volume = value.recording_start_sound_volume.min(200);
        if !matches!(value.recording_time_limit_minutes, 10 | 20 | 30 | 60) {
            value.recording_time_limit_minutes = default_recording_limit();
        }
        if !crate::overlay::POSITIONS
            .iter()
            .any(|(code, _)| *code == value.overlay_position)
        {
            value.overlay_position = crate::overlay::DEFAULT_POSITION.into();
        }
        if let Some(first) = value.shortcuts.first() { value.shortcut = first.clone(); }
        value.legacy_play_recording_start_sound = None;
        Some(value)
    }
}

#[derive(Default)]
pub struct Rule {
    pub from: String,
    pub to: String,
    pub command: bool,
}

impl Rule {
    pub fn parse(line: &str) -> Option<Self> {
        let (left, right) = parse_replacement(line)?;
        let command = line.split_once("=>").is_some_and(|(raw, _)| raw.ends_with('='));
        let from = if command { left.strip_suffix('=')?.trim() } else { left };
        (!from.is_empty()).then(|| Self { from: from.into(), to: right.into(), command })
    }

    pub fn encode(&self) -> String {
        let arrow = if self.command { "==>" } else { "=>" };
        format!("{} {arrow} {}", self.from, self.to)
    }
}

/// 사용자가 화살표를 `->`로 쓰는 경우도 같은 뜻으로 받아 준다.
pub fn parse_replacement(line: &str) -> Option<(&str, &str)> {
    let (from, to) = ["=>", "->"]
        .iter()
        .find_map(|separator| line.split_once(separator))?;
    let from = from.trim();
    (!from.is_empty()).then(|| (from, to.trim()))
}

/// 로그·녹음 원본 보존 기간(시간)과 설정 화면 표시 이름.
pub const LOG_RETENTION_OPTIONS: [(u32, &str); 4] =
    [(1, "1시간"), (24, "1일"), (168, "7일"), (720, "30일")];

fn default_log_retention() -> u32 {
    168
}

fn deserialize_log_retention<'de, D>(deserializer: D) -> Result<u32, D::Error>
where
    D: Deserializer<'de>,
{
    let value = toml::Value::deserialize(deserializer)?;
    Ok(value
        .as_integer()
        .and_then(|hours| u32::try_from(hours).ok())
        .filter(|hours| {
            LOG_RETENTION_OPTIONS
                .iter()
                .any(|(option, _)| option == hours)
        })
        .unwrap_or_else(default_log_retention))
}

fn default_recording_limit() -> u16 {
    30
}

fn deserialize_recording_limit<'de, D>(deserializer: D) -> Result<u16, D::Error>
where
    D: Deserializer<'de>,
{
    let value = toml::Value::deserialize(deserializer)?;
    Ok(value
        .as_integer()
        .and_then(|minutes| u16::try_from(minutes).ok())
        .filter(|minutes| matches!(minutes, 10 | 20 | 30 | 60))
        .unwrap_or_else(default_recording_limit))
}

#[cfg(test)]
mod tests {
    #[test]
    fn legacy_and_multiple_recording_shortcuts_roundtrip() {
        let legacy = super::Settings::from_config("shortcut = \"right_ctrl\"").unwrap();
        assert_eq!(legacy.recording_shortcuts(), vec!["right_ctrl"]);
        let multiple = super::Settings::from_config("shortcut = \"left_alt\"\nshortcuts = [\"right_alt\", \"f8\"]").unwrap();
        assert_eq!(multiple.recording_shortcuts(), vec!["right_alt", "f8"]);
        assert_eq!(multiple.shortcut, "right_alt");
        let restored = super::Settings::from_config(&multiple.config_text().unwrap()).unwrap();
        assert_eq!(restored.recording_shortcuts(), multiple.recording_shortcuts());
        assert!(super::Settings::from_config("shortcuts = [42]").is_none());
    }

    use super::{parse_replacement, Settings};

    #[test]
    fn engine_migration_and_provider_credentials_stay_separate() {
        use super::{Engine, Provider};
        let mut settings = Settings::from_config("").unwrap();
        assert_eq!(settings.transcription_engine, Engine::Auto);
        settings.api_key = "gsk_legacy_fixture".into();
        settings.resolve_api_key(|_| None);
        assert_eq!(settings.provider(), Some(Provider::Groq));
        assert_eq!(settings.api_key, "gsk_legacy_fixture");
        settings.transcription_engine = Engine::OpenAi;
        settings.resolve_api_key(|_| None);
        assert!(settings.api_key.is_empty());
        assert_eq!(settings.api_keys.get("groq").unwrap(), "gsk_legacy_fixture");
        settings.resolve_api_key(|name| {
            Some(
                if name == "OPENAI_API_KEY" {
                    "sk-openai_fixture"
                } else {
                    "sk_wrong_provider"
                }
                .into(),
            )
        });
        assert_eq!(settings.api_key, "sk-openai_fixture");
        assert!(!settings.api_keys.contains_key("elevenlabs"));
        settings.transcription_engine = Engine::System;
        settings.resolve_api_key(|_| None);
        assert_eq!(settings.api_key, "sk-openai_fixture");
        assert_eq!(settings.provider(), Some(Provider::OpenAi));
        let config = settings.config_text().unwrap();
        let loaded = Settings::from_config(&config).unwrap();
        assert_eq!(loaded.transcription_engine, Engine::OpenAi);
        assert!(config.contains("openai, elevenlabs, groq"));
        assert!(!config.contains("sk-openai_fixture"));
        assert!(!config.contains("gsk_legacy_fixture"));
    }

    #[test]
    fn retired_system_engine_restores_saved_provider_or_defaults_to_openai() {
        use super::{Engine, Provider};
        let mut settings = Settings::from_config("transcription_engine = \"system\"").unwrap();
        settings
            .api_keys
            .insert("groq".into(), "gsk_saved_fixture".into());
        settings.resolve_api_key(|_| None);
        assert_eq!(settings.transcription_engine, Engine::Groq);
        assert_eq!(settings.api_key, "gsk_saved_fixture");
        assert_eq!(settings.provider(), Some(Provider::Groq));

        let mut empty = Settings::from_config("transcription_engine = \"system\"").unwrap();
        empty.resolve_api_key(|_| None);
        assert_eq!(empty.transcription_engine, Engine::OpenAi);
        assert!(empty.api_key.is_empty());

        let mut environment = Settings::from_config("transcription_engine = \"system\"").unwrap();
        environment
            .resolve_api_key(|name| (name == "ELEVENLABS_API_KEY").then(|| "sk_fixture".into()));
        assert_eq!(environment.transcription_engine, Engine::ElevenLabs);
        assert_eq!(environment.api_key, "sk_fixture");
    }

    #[test]
    fn documented_config_roundtrips_values_and_excludes_api_key() {
        let mut value = Settings::default();
        value.api_key = "gsk_private_dummy".into();
        value.language = "ja".into();
        value.auto_send = false;
        value.keyterms = vec!["A # B".into(), "quoted \"name\"".into()];
        value.replacements = vec!["a => b=c".into(), "say => [enter]".into()];
        let config = value.config_text().unwrap();
        assert!(!config.contains("gsk_private_dummy"));
        assert!(config.contains("1초 넘게 누르고 있으면 뗄 때 녹음을 끝낸다"));
        let loaded = Settings::from_config(&config).unwrap();
        assert_eq!(loaded.language, value.language);
        assert_eq!(loaded.auto_send, value.auto_send);
        assert_eq!(loaded.keyterms, value.keyterms);
        assert_eq!(loaded.replacements, value.replacements);
    }

    #[test]
    fn replacement_lines_accept_both_arrows_and_drop_broken_ones() {
        assert_eq!(
            parse_replacement("비디오 스튜 => VideoStew"),
            Some(("비디오 스튜", "VideoStew"))
        );
        assert_eq!(parse_replacement("지피티->GPT"), Some(("지피티", "GPT")));
        assert_eq!(parse_replacement("지울 말 =>"), Some(("지울 말", "")));
        assert_eq!(parse_replacement("=> 바꿀 말"), None);
        assert_eq!(parse_replacement("화살표 없음"), None);
    }

    #[test]
    fn command_aliases_match_only_original_utterance() {
        let mut fuzzy = Settings::default();
        fuzzy.replacements = vec!["취소 ==> cancel".into()];
        fuzzy.command_similarity = 75;
        assert_eq!(fuzzy.apply_replacements("취쇼"), "cancel");
        assert_eq!(fuzzy.replace_text("취쇼", false), "취쇼");
        fuzzy.command_similarity = 76;
        assert_eq!(fuzzy.apply_replacements("취쇼"), "취쇼");
        let mut settings = Settings::default();
        settings.replacements = ["클리어 => 일반", "지워 => 클리어", "/clear => other", "클리어, clear ==> /clear", "clear ==> /second", "a,b => x,y"]
            .into_iter().map(String::from).collect();
        for line in &settings.replacements {
            assert_eq!(&super::Rule::parse(line).unwrap().encode(), line);
        }
        assert_eq!(settings.apply_replacements(" Clear?! "), "/clear");
        assert_eq!(settings.apply_replacements("“클리어。”"), "/clear");
        assert_eq!(settings.apply_replacements("클리어 해줘"), "일반 해줘");
        assert_eq!(settings.apply_replacements("지워"), "클리어");
        assert_eq!(settings.apply_replacements("!?"), "!?");
        assert_eq!(settings.apply_replacements("a,b"), "x,y");
        assert_eq!(settings.apply_replacements("a"), "a");
        assert_eq!(settings.apply_replacements("clear all"), "clear all");
    }

    #[test]
    fn realtime_only_for_matching_engines() {
        use super::Engine;
        let mut value = Settings::default();
        assert_eq!(value.live_input, "direct");
        for mode in ["bubble", "auto", "direct"] {
            let loaded = Settings::from_config(&format!("live_input = \"{mode}\"")).unwrap();
            assert_eq!(loaded.live_input, mode);
        }
        value.transcription_engine = Engine::ElevenLabs;
        value.api_key = "sk_test_key".into();
        assert_eq!(value.live_model(), None);
        value.elevenlabs_model = "scribe_v3_live".into();
        assert_eq!(value.live_model(), Some("scribe_v3_live"));
        value.use_file_models();
        assert_eq!(value.elevenlabs_model, "scribe_v3");
    }

    #[test]
    fn replacements_apply_in_order_before_pasting() {
        let settings = Settings::from_config(
            "replacements = [\"비디오 스튜 => VideoStew\", \"VideoStew => 비디오스튜\"]",
        )
        .unwrap();
        assert_eq!(
            settings.apply_replacements("오늘 비디오 스튜 소식"),
            "오늘 비디오스튜 소식"
        );
        assert_eq!(settings.apply_replacements("고칠 게 없다"), "고칠 게 없다");
    }

    #[test]
    fn migrates_disabled_start_sound_to_zero_volume() {
        let settings = Settings::from_config("play_recording_start_sound = false").unwrap();
        assert_eq!(settings.recording_start_sound_volume, 0);
    }

    #[test]
    fn explicit_volume_overrides_legacy_checkbox() {
        let settings = Settings::from_config(
            "play_recording_start_sound = false\nrecording_start_sound_volume = 150",
        )
        .unwrap();
        assert_eq!(settings.recording_start_sound_volume, 150);
    }

    #[test]
    fn log_retention_defaults_to_a_week_and_rejects_unknown_values() {
        let hours = |text| Settings::from_config(text).unwrap().log_retention_hours;
        assert_eq!(hours(""), 168);
        assert_eq!(hours("log_retention_hours = 720"), 720);
        assert_eq!(hours("log_retention_hours = 5"), 168);
        assert_eq!(hours("log_retention_hours = \"long\""), 168);
    }

    #[test]
    fn overlay_position_defaults_and_rejects_unknown_values() {
        assert_eq!(Settings::from_config("overlay_position = \"minimal_bottom_right\"")
            .unwrap().overlay_position, "minimal_bottom_right");
        assert_eq!(
            Settings::from_config("").unwrap().overlay_position,
            "bottom_center"
        );
        assert_eq!(
            Settings::from_config("overlay_position = \"top_right\"")
                .unwrap()
                .overlay_position,
            "top_right"
        );
        assert_eq!(
            Settings::from_config("overlay_position = \"somewhere\"")
                .unwrap()
                .overlay_position,
            "bottom_center"
        );
    }

    #[test]
    fn recording_limit_defaults_and_rejects_invalid_values() {
        assert_eq!(
            Settings::from_config("")
                .unwrap()
                .recording_time_limit_minutes,
            30
        );
        assert_eq!(
            Settings::from_config("recording_time_limit_minutes = 60")
                .unwrap()
                .recording_time_limit_minutes,
            60
        );
        assert_eq!(
            Settings::from_config("recording_time_limit_minutes = 45")
                .unwrap()
                .recording_time_limit_minutes,
            30
        );
        assert_eq!(
            Settings::from_config("recording_time_limit_minutes = \"long\"")
                .unwrap()
                .recording_time_limit_minutes,
            30
        );
    }
}
