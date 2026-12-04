import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-39", "bin", "reVC.exe")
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

atlas_done_at = None
obs_start = None
for i in range(48):
    time.sleep(5)
    text = read_log()
    if "crowd atlas slot=11" in text and atlas_done_at is None:
        atlas_done_at = time.time()
        print("all atlases captured at t+%ds" % (5 * (i + 1)))
    if atlas_done_at and obs_start is None:
        obs_start = time.time()
    if obs_start and time.time() - obs_start > 45:
        break
    if proc.poll() is not None:
        print("process exited", proc.returncode)
        break

lines = read_log().splitlines()
print("=== atlas lines ===")
for line in lines:
    if "atlas" in line or "crowd built" in line:
        print(line)

print("=== telemetry (last 12) ===")
tele = [l for l in lines if "| peds area=" in l]
for line in tele[-12:]:
    print(line)

print("=== max values ===")
max_sun300 = 0
max_special = 0
max_sunbathe = 0
for line in tele:
    try:
        f = dict(p.split("=") for p in line.split("|")[1].strip().split() if "=" in p)
        max_sun300 = max(max_sun300, int(f.get("sun300", 0)))
        max_special = max(max_special, int(f.get("special", 0)))
        max_sunbathe = max(max_sunbathe, int(f.get("sunbathe", 0)))
    except Exception:
        pass
print("max sun300=%d max special=%d max sunbathe(in 800m)=%d" % (max_sun300, max_special, max_sunbathe))
print("telemetry samples:", len(tele))

print("=== hitch/step lines ===")
for line in lines:
    if "hitch" in line or " step crowd=" in line:
        print(line)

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
