use windows::{
    core::BSTR,
    Win32::{
        System::Com::{CoCreateInstance, CLSCTX_INPROC_SERVER},
        UI::Accessibility::{
            CUIAutomation, IUIAutomation, IUIAutomationElement, IUIAutomationTextPattern,
            IUIAutomationTextRange, TextPatternRangeEndpoint_End as END,
            TextPatternRangeEndpoint_Start as START, UIA_TextPatternId,
            UIA_DocumentControlTypeId, UIA_EditControlTypeId,
        },
    },
};

#[derive(Clone, Copy)]
pub enum Edit { Append, Replace, Verify }

// Kept on the UI thread, where COM is initialized. Never store surrounding text.
#[derive(Clone)]
pub struct Editor {
    automation: IUIAutomation,
    field: IUIAutomationElement,
    start: usize,
}

unsafe fn before_caret(field: &IUIAutomationElement) -> Option<IUIAutomationTextRange> {
    let kind = field.CurrentControlType().ok()?;
    if kind != UIA_EditControlTypeId && kind != UIA_DocumentControlTypeId {
        return None;
    }
    if field.CurrentIsPassword().ok()?.as_bool() || !field.CurrentHasKeyboardFocus().ok()?.as_bool() {
        return None;
    }
    let pattern: IUIAutomationTextPattern = field.GetCurrentPatternAs(UIA_TextPatternId).ok()?;
    let selection = pattern.GetSelection().ok()?;
    if selection.Length().ok()? != 1 {
        return None;
    }
    let caret = selection.GetElement(0).ok()?;
    if caret.CompareEndpoints(START, &caret, END).ok()? != 0 {
        return None;
    }
    let range = pattern.DocumentRange().ok()?;
    range.MoveEndpointByRange(END, &caret, END).ok()?;
    Some(range)
}

fn owns(before: &[u16], start: usize, written: &str) -> bool {
    before.get(start..).is_some_and(|tail| tail.iter().copied().eq(written.encode_utf16()))
}

impl Editor {
    pub unsafe fn capture() -> Option<Self> {
        let automation: IUIAutomation = CoCreateInstance(&CUIAutomation, None, CLSCTX_INPROC_SERVER).ok()?;
        let field = automation.GetFocusedElement().ok()?;
        // Avoid copying an unbounded document on every partial transcript.
        let start = before_caret(&field)?.GetText(65536).ok()?.len();
        if start >= 65536 { return None; }
        Some(Self { automation, field, start })
    }

    pub unsafe fn prepare(&self, written: &str, action: Edit) -> Option<()> {
        let current = self.automation.GetFocusedElement().ok()?;
        if !self.automation.CompareElements(&current, &self.field).ok()?.as_bool() {
            return None;
        }
        let range = before_caret(&current)?;
        if matches!(action, Edit::Append) && !written.is_empty() {
            let pattern: IUIAutomationTextPattern = current.GetCurrentPatternAs(UIA_TextPatternId).ok()?;
            if range.CompareEndpoints(END, &pattern.DocumentRange().ok()?, END).ok()? == 0
                && range.GetText((self.start + 1) as i32).ok()?.len() > self.start {
                return Some(());
            }
        }
        let limit = i32::try_from(self.start + written.encode_utf16().count() + 1).ok()?;
        if !owns(range.GetText(limit).ok()?.as_wide(), self.start, written) {
            return None;
        }
        if matches!(action, Edit::Replace) {
            // UIA character units can be graphemes. Find the exact range instead
            // of moving left by a guessed number of keyboard events.
            let found = range.FindText(&BSTR::from(written), true, false).ok()?;
            if found.CompareEndpoints(END, &range, END).ok()? != 0
                || !owns(found.GetText(-1).ok()?.as_wide(), 0, written)
            {
                return None;
            }
            found.Select().ok()?;
            let pattern: IUIAutomationTextPattern = current.GetCurrentPatternAs(UIA_TextPatternId).ok()?;
            let selection = pattern.GetSelection().ok()?;
            if selection.Length().ok()? != 1 || !found.Compare(&selection.GetElement(0).ok()?).ok()?.as_bool() {
                return None;
            }
        }
        Some(())
    }
}

#[test]
fn live_range_requires_exact_anchor_and_text() {
    let before: Vec<_> = "🐈 사과를".encode_utf16().collect();
    assert!(owns(&before, 3, "사과를"));
    assert!(!owns(&before, 2, "사과를"));
    assert!(!owns(&before, 3, "사과"));
    assert!(!owns(&before, 3, "사과는"));
    assert!(!owns(&before, 20, ""));
}
