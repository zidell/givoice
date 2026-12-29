"""Exercise the offline debug editor on the dedicated API 35 Pixel 5 AVD."""
import subprocess
import re
import time
from xml.etree import ElementTree

APP = "io.github.zidell.givoice"
VOICE = APP + "/.VoiceIme"
LATIN = "com.android.inputmethod.latin/.LatinIME"


def adb(*args):
    return subprocess.check_output(["adb", "-s", "emulator-5560", *args], text=True).strip()


def shell(*args):
    return adb("shell", *args)


def wait_for(check, label):
    for _ in range(40):
        if check():
            return
        time.sleep(0.2)
    raise RuntimeError(label)


def selected(ime):
    wait_for(lambda: shell("settings", "get", "secure", "default_input_method") == ime, ime)


def window(kind):
    wait_for(lambda: "type=TYPE_" + kind in shell("dumpsys", "accessibility"), kind)
    time.sleep(0.5)


def tap(x, y):
    shell("input", "tap", str(x), str(y))


def tap_return():
    overlay = next(line for line in shell("dumpsys", "accessibility").splitlines()
                   if "type=TYPE_ACCESSIBILITY_OVERLAY" in line and "bounds=Rect(" in line)
    x1, y1, x2, y2 = map(int, re.findall(r"\d+", overlay.split("bounds=Rect(")[1].split(")")[0]))
    tap((x1 + x2) // 2, (y1 + y2) // 2)


def editor():
    shell("uiautomator", "dump", "/data/local/tmp/givoice.xml")
    return ElementTree.fromstring(adb("exec-out", "cat", "/data/local/tmp/givoice.xml"))


def tap_field(name):
    node = next(n for n in editor().iter("node") if n.get("content-desc") == name)
    x1, y1, x2, y2 = map(int, re.findall(r"\d+", node.get("bounds")))
    tap((x1 + x2) // 2, (y1 + y2) // 2)


def close_keyboard():
    shell("input", "keyevent", "4")
    selected(VOICE)
    time.sleep(0.5)


def cached_recordings():
    return len([name for name in shell("run-as", APP, "ls", "cache").splitlines()
                if name.startswith("voice-") and name.endswith((".webm", ".m4a"))])


def recording():
    return "(running)" in shell("cmd", "appops", "get", APP, "RECORD_AUDIO")


def return_to_idle():
    tap_return()
    selected(VOICE)
    window("INPUT_METHOD")
    # Cover the delayed focus restoration as well as the initial switch.
    for _ in range(5):
        if recording():
            raise RuntimeError("Returning to Givoice must never start recording")
        time.sleep(0.2)
    tap(535, 2135)
    wait_for(recording, "The center button must start recording after return")
    tap(230, 2135)
    wait_for(lambda: not recording(), "Cancel after return failed")


if adb("emu", "avd", "name").splitlines()[0] != "Givoice35":
    raise RuntimeError("Only Givoice35 is supported")
if "1080x2340" not in shell("wm", "size"):
    raise RuntimeError("Use the Pixel 5 profile")
if APP + "/.ReturnService" not in shell("settings", "get", "secure", "enabled_accessibility_services"):
    raise RuntimeError("Enable Givoice return first")
def enabled(name):
    return shell("run-as", APP, "grep", "-c", f"'name=\"{name}\" value=\"true\"'", "shared_prefs/voice.xml", "||", "true") == "1"


auto_send = enabled("auto_send")
shell("input", "keyevent", "KEYCODE_WAKEUP")
shell("wm", "dismiss-keyguard")
shell("ime", "set", VOICE)
shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor")
time.sleep(1)
for _ in range(4):
    tap(180, 220)
    time.sleep(0.6)
    if "type=TYPE_INPUT_METHOD" in shell("dumpsys", "accessibility"):
        break
window("INPUT_METHOD")
def field_value(name):
    node = next(n for n in editor().iter("node") if n.get("content-desc") == name)
    return node.get("text")


tap_field("Send")
shell("input", "text", "hello")
tap(845, 2100)
wait_for(lambda: field_value("Sent 1") in ("", "Send"), "Manual send failed")
tap_field("Other")
shell("input", "text", "12345678901234567890")
tap(230, 2100)
if field_value("Other") != "1234567890123456789":
    raise RuntimeError("A tap must delete exactly one character")
shell("input", "swipe", "230", "2100", "230", "2100", "950")
time.sleep(0.3)
remaining = field_value("Other")
if not 1 <= len(remaining) < 18 or remaining != field_value("Other"):
    raise RuntimeError("Backspace did not repeat and stop on release")
shell("input", "swipe", "230", "2100", "540", "2100", "500")
if field_value("Other") != remaining[:-1]:
    raise RuntimeError("Dragging outside backspace must stop repeats")
print("PASS: manual send, backspace tap, hold, release and drag-out")
shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor")
time.sleep(1)
tap(180, 220)
window("INPUT_METHOD")
# A system switch must offer a return button without changing the user's default on hide.
shell("ime", "set", LATIN)
selected(LATIN)
time.sleep(0.8)
if "mInputShown=true" not in shell("dumpsys", "input_method"):
    tap_field("Message")
window("ACCESSIBILITY_OVERLAY")
shell("input", "keyevent", "4")
time.sleep(1)
selected(LATIN)
tap(180, 220)
window("ACCESSIBILITY_OVERLAY")
return_to_idle()
tap(80, 2135)
selected(LATIN)
window("ACCESSIBILITY_OVERLAY")
return_to_idle()
tap(80, 2135)
selected(LATIN)
window("ACCESSIBILITY_OVERLAY")
# A deliberate keyboard switch survives sending, hiding and focusing another field.
tap_field("Chat")
shell("input", "text", "draft")
send_button = next(n for n in editor().iter("node") if n.get("text") == "전송")
x1, y1, x2, y2 = map(int, re.findall(r"\d+", send_button.get("bounds")))
tap((x1 + x2) // 2, (y1 + y2) // 2)
field_value("Chat sent 1")
if "mInputShown=true" in shell("dumpsys", "input_method"):
    shell("input", "keyevent", "4")
time.sleep(1)
selected(LATIN)
if recording():
    raise RuntimeError("Hiding the typing keyboard must not start recording")
tap(180, 345)
window("ACCESSIBILITY_OVERLAY")
selected(LATIN)
return_to_idle()
print("PASS: manual keyboard selection survives send, hide and reopen until microphone tap")
tap(180, 470)
selected(LATIN)
window("ACCESSIBILITY_OVERLAY")
close_keyboard()
tap(180, 220)
window("INPUT_METHOD")
selected(VOICE)
tap(535, 2135)
time.sleep(1)
tap(230, 2135)
time.sleep(0.5)
shell("input", "swipe", "535", "2135", "535", "2135", "1600")
time.sleep(1)
tap(535, 2135)
time.sleep(1)
tap(535, 2135)
time.sleep(1)
tap_field("Retry")
time.sleep(0.7)
for retry in (False, True):
    shell("input", "swipe", "535", "2135", "535", "2135", "1400")
    time.sleep(0.8)
    if cached_recordings():
        raise RuntimeError("A retry must stay in memory")
    if retry:
        tap(535, 2135)
    else:
        tap_field("Other")
    wait_for(lambda: cached_recordings() == 0, "Temporary recording was not removed")
    if not retry:
        tap_field("Retry")
        time.sleep(0.7)
tap_field("Send")
time.sleep(1)
tap(535, 2135)
time.sleep(1)
tap(845, 2135)
time.sleep(1.5)
tap(535, 2135)
time.sleep(1)
root = editor()
field = next(n for n in root.iter("node") if n.get("content-desc") == "Message")
expected = "Givoice 테스트" + ("\n" if auto_send else "")
if field.get("text") != ("" if auto_send else " ").join([expected, expected]):
    raise RuntimeError("Expected exactly two offline results")
retried = next(n for n in root.iter("node") if n.get("content-desc") == "Retry")
if retried.get("text") != expected:
    raise RuntimeError("Expected exactly one result after retry")
send = next(n for n in root.iter("node") if n.get("content-desc") == ("Sent 2" if auto_send else "Sent 1"))
if not auto_send and send.get("text") != "Givoice 테스트":
    raise RuntimeError("Only the explicit send should dispatch when auto-send is off")
if auto_send:
    shell("input", "text", "draft")
    shell("input", "swipe", "535", "2135", "535", "2135", "1400")
    time.sleep(1)
    if field_value("Sent 2") != "draft Givoice 테스트":
        raise RuntimeError("A delayed SEND must not submit an existing draft")
print("PASS: continuous recording, auto-send =", auto_send)
print("PASS: one-tap return, hide/reopen, password, cancel, hold, toggle, retry, focus cleanup")

for ambiguous in ((False, True) if auto_send else ()):
    shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor",
          "--ez", "ambiguous", str(ambiguous).lower())
    time.sleep(1)
    tap_field("Chat")
    window("INPUT_METHOD")
    shell("input", "text", "hello")
    tap(845, 2100)
    time.sleep(0.5)
    if ambiguous:
        if field_value("Chat") != "hello":
            raise RuntimeError("Ambiguous buttons must not receive a click or an Enter")
        continue
    field_value("Chat sent 1")
    if auto_send:
        shell("input", "swipe", "535", "2135", "535", "2135", "1400")
        time.sleep(1)
        field_value("Chat sent 2")
        shell("input", "text", "draft")
        shell("input", "swipe", "535", "2135", "535", "2135", "1400")
        time.sleep(1)
        if field_value("Chat sent 2") != "draft Givoice 테스트":
            raise RuntimeError("Auto-send must preserve an existing draft")
print("PASS: adjacent send action and ambiguous buttons, auto-send =", auto_send)

if auto_send:
    shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor", "--ez", "toolbar", "true")
    time.sleep(1)
    tap_field("Chat")
    window("INPUT_METHOD")
    tap(535, 2135)
    time.sleep(1)
    tap(845, 2135)
    time.sleep(1.5)
    tap(535, 2135)
    time.sleep(1)
    field_value("Chat sent 2")
    print("PASS: continuous recording across editor restart and toolbar send below input")

    shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor",
          "--ez", "toolbar", "true", "--ez", "scrollEditor", "true")
    time.sleep(1)
    tap_field("Chat")
    window("INPUT_METHOD")
    shell("input", "swipe", "535", "2135", "535", "2135", "1400")
    time.sleep(1)
    field_value("Chat sent 1")
    print("PASS: send button below a scrollable editor")

for keep_recording in (False, True):
    shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor")
    time.sleep(1)
    tap_field("Message")
    window("INPUT_METHOD")
    tap(535, 2135)
    wait_for(recording, "The microphone never started")
    if keep_recording:
        time.sleep(0.6)
        tap(845, 2135)
        time.sleep(1)
        wait_for(recording, "The next recording never started")
    shell("input", "keyevent", "KEYCODE_SLEEP")
    try:
        wait_for(lambda: not recording(), "Screen off must release the microphone")
        if cached_recordings():
            raise RuntimeError("Audio persisted after sleep")
    finally:
        shell("input", "keyevent", "KEYCODE_WAKEUP")
        shell("wm", "dismiss-keyguard")
    time.sleep(1)
    if recording():
        raise RuntimeError("Wake must not restart capture")
print("PASS: screen off cancels capture and wake leaves microphone off")
shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor")
tap_field("Message")
wait_for(lambda: "mInputShown=true" in shell("dumpsys", "input_method"), "Keyboard hidden after wake")
window("INPUT_METHOD")
tap(995, 2135)
wait_for(lambda: any("mCurrentFocus=" in line and "givoice.SettingsActivity" in line
                     for line in shell("dumpsys", "window").splitlines()),
         "The gear should open settings")
if any(n.get("content-desc") == "Retry" for n in editor().iter("node")):
    raise RuntimeError("Gear reopened the test editor")
print("PASS: gear opens settings")
