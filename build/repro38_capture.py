import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-38", "bin", "reVC.exe")
LOG = os.path.join(GAME_DIR, "reVC-beach-event.log")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010


def windows_for_pid(pid):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hwnd, lparam):
        wpid = ctypes.c_ulong()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value == pid and user32.IsWindowVisible(hwnd):
            n = user32.GetWindowTextLengthW(hwnd)
            buf = ctypes.create_unicode_buffer(n + 1)
            user32.GetWindowTextW(hwnd, buf, n + 1)
            found.append((hwnd, buf.value))
        return True

    user32.EnumWindows(cb, 0)
    return found


def read_log():
    try:
        with open(LOG, "rb") as f:
            return f.read().decode("gbk", "replace")
    except OSError:
        return ""


if os.path.exists(LOG):
    prev = os.path.join(GAME_DIR, "reVC-beach-event.prev.log")
    try:
        os.replace(LOG, prev)
    except OSError:
        pass
for name in os.listdir(GAME_DIR):
    if name.startswith("beach_sprite_") and name.endswith(".png"):
        try:
            os.remove(os.path.join(GAME_DIR, name))
        except OSError:
            pass

env = dict(os.environ)
env["REVC_CROWD_ATLAS_DUMP"] = "1"
env["REVC_BEACH_WINDOW"] = "1"
proc = subprocess.Popen([EXE, "-beachtest"], cwd=GAME_DIR, env=env)
print("pid", proc.pid)

started = None
last_len = 0
for i in range(40):
    time.sleep(5)
    text = read_log()
    if len(text) != last_len:
        print("t+%ds alive=%s log=%d" % (5 * (i + 1), proc.poll() is None, len(text)))
        last_len = len(text)
    if "atlas begin" in text and started is None:
        started = time.time()
        print("atlas capture started at t+%ds" % (5 * (i + 1)))
    if started and time.time() - started > 15:
        break
    if proc.poll() is not None:
        print("process exited", proc.returncode)
        break

print("=== atlas lines ===")
for line in read_log().splitlines():
    if "atlas" in line or "crowd built" in line or "hitch" in line or "step " in line:
        print(line)

print("=== tail ===")
print("\n".join(read_log().splitlines()[-25:]))

print("sprites:")
for name in sorted(os.listdir(GAME_DIR)):
    if name.startswith("beach_sprite_") and name.endswith(".png"):
        print(" ", name, os.path.getsize(os.path.join(GAME_DIR, name)))

assertlog = os.path.join(GAME_DIR, "reVC-assert.log")
if os.path.exists(assertlog):
    print("ASSERT LOG:")
    with open(assertlog, "rb") as f:
        print(f.read()[-6000:].decode("latin1", "replace"))

for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=20))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")
