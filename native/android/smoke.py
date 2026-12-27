"""Exercise only the dedicated API 35 Pixel 5 AVD with offline mode enabled."""
import subprocess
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


def close_keyboard():
    shell("input", "keyevent", "4")
    selected(VOICE)
    time.sleep(0.5)


if adb("emu", "avd", "name").splitlines()[0] != "Givoice35":
    raise RuntimeError("Only Givoice35 is supported")
if "1080x2340" not in shell("wm", "size"):
    raise RuntimeError("Use the Pixel 5 profile")
if APP + "/.ReturnService" not in shell("settings", "get", "secure", "enabled_accessibility_services"):
    raise RuntimeError("Enable Givoice return first")
# Read only the offline flag inside the debug sandbox. Never print preferences.
if shell("run-as", APP, "grep", "-c", "'name=\"offline\" value=\"true\"'", "shared_prefs/voice.xml") != "1":
    raise RuntimeError("Enable offline testing first")
shell("ime", "set", VOICE)
shell("am", "start", "-W", "-f", "0x10008000", "-n", APP + "/.TestEditor")
time.sleep(1)
tap(180, 220)
window("INPUT_METHOD")
tap(80, 2135)
selected(LATIN)
window("ACCESSIBILITY_OVERLAY")
tap(1005, 1370)
selected(VOICE)
time.sleep(1)
tap(80, 2135)
selected(LATIN)
window("ACCESSIBILITY_OVERLAY")
close_keyboard()
tap(180, 345)
window("INPUT_METHOD")
selected(VOICE)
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
shell("uiautomator", "dump", "/data/local/tmp/givoice.xml")
root = ElementTree.fromstring(adb("exec-out", "cat", "/data/local/tmp/givoice.xml"))
field = next(n for n in root.iter("node") if n.get("content-desc") == "Message")
if field.get("text") != "Givoice 테스트" * 2:
    raise RuntimeError("Expected exactly two offline results")
print("PASS: one-tap return, hide/reopen, password, cancel, hold, toggle")
