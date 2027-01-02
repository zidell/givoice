use unicode_segmentation::UnicodeSegmentation;

/// Pin what the user saw at Backspace. Later recognition may change that
/// prefix, but only speech beyond it should be appended to the edited text.
#[derive(Default)]
pub struct Caption {
    source: String,
    kept: String,
}

impl Caption {
    pub fn apply(&self, raw: &str) -> String {
        if self.source.is_empty() {
            return raw.to_owned();
        }
        let tail = if let Some(rest) = raw.strip_prefix(&self.source) {
            rest.trim_start_matches(['.', ',', '!', '?', '。', '！', '？', '…']).to_owned()
        } else {
            let mut tail = String::new();
            for word in raw.split_whitespace().skip(self.source.split_whitespace().count()) {
                tail.push(' ');
                tail.push_str(word);
            }
            tail
        };
        let mut result = self.kept.clone();
        if result.is_empty() || result.ends_with(char::is_whitespace) {
            result.push_str(tail.trim_start());
        } else {
            result.push_str(&tail);
        }
        result
    }

    pub fn delete(&mut self, raw: &str) {
        let mut line = self.apply(raw);
        if let Some((offset, _)) = line.grapheme_indices(true).next_back() {
            line.truncate(offset);
            self.kept = line;
            raw.clone_into(&mut self.source);
        }
    }
}

#[test]
fn edits_survive_revisions_and_continue() {
    let mut edit = Caption::default();
    let first = "오늘 날씨👩‍💻";
    edit.delete(first);
    assert_eq!(edit.apply(first), "오늘 날씨");
    edit.delete(first);
    assert_eq!(edit.apply("오늘 날씨."), "오늘 날");
    assert_eq!(edit.apply("오늘 날씨. 다시"), "오늘 날 다시");
    edit.delete("오늘 날씨. 다시");
    assert_eq!(edit.apply("오늘 날씨. 다시 말해"), "오늘 날 다 말해");
    let mut all = Caption::default();
    all.delete("말");
    assert_eq!(all.apply("말."), "");
    assert_eq!(all.apply("말. 다음"), "다음");
}
