import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "reVC-HunterTest.exe")
CRASH = os.path.join(GAME_DIR, "reVC-crash.txt")
DRONE_LOG = os.path.join(GAME_DIR, "reVC-drone.log")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010
VK_RETURN = 0x0D


def file_state(path):
    if not os.path.exists(path):
        return None
    st = os.stat(path)
    return (st.st_size, st.st_mtime)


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


def press_enter():
    user32.keybd_event(VK_RETURN, 0, 0, 0)
    time.sleep(0.05)
    user32.keybd_event(VK_RETURN, 0, 2, 0)


try:
    os.remove(DRONE_LOG)
except FileNotFoundError:
    pass

before = file_state(CRASH)
env = os.environ.copy()
env["REVC_DRONE_AUTOTEST"] = "1"
target = os.environ.get("DRONE_TARGET")
if target:
    env["REVC_DRONE_AUTOTEST_TARGET"] = target
if os.environ.get("DRONE_FRONT") == "1":
    env["REVC_DRONE_AUTOTEST_FRONT"] = "1"
proc = subprocess.Popen([EXE], cwd=GAME_DIR, env=env)
print("pid", proc.pid, flush=True)
time.sleep(8)
wins = windows_for_pid(proc.pid)
print("windows", wins, flush=True)
game = [h for h, t in wins if "Vice City" in t]
if game:
    user32.SetForegroundWindow(game[0])
    time.sleep(1)
    press_enter()
    time.sleep(2)
    press_enter()
    print("sent start keys", flush=True)
    time.sleep(8)
    press_enter()

from PIL import ImageGrab

shots = os.path.join(GAME_DIR, "build", "drone_shots")
os.makedirs(shots, exist_ok=True)
for old in os.listdir(shots):
    if old.endswith(".png"):
        os.remove(os.path.join(shots, old))

for i in range(32):
    time.sleep(2)
    alive = proc.poll() is None
    if game:
        user32.SetForegroundWindow(game[0])
    try:
        ImageGrab.grab().save(os.path.join(shots, "shot_%02d.png" % i))
    except OSError as e:
        print("shot error", e, flush=True)
    hung = user32.IsHungAppWindow(game[0]) if game else False
    print("t+%ds alive=%s hung=%s" % (11 + 2 * i, alive, hung), flush=True)
    if not alive:
        break

after = file_state(CRASH)
print("crash_before", before, flush=True)
print("crash_after", after, flush=True)
print("crash_unchanged", before == after, flush=True)

try:
    with open(DRONE_LOG, "r", encoding="utf-8", errors="replace") as f:
        lines = f.readlines()
    print("drone_log_lines", len(lines), flush=True)
    for line in lines[-30:]:
        print(line.rstrip(), flush=True)
except FileNotFoundError:
    print("drone log missing", flush=True)

for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=20), flush=True)
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED", flush=True)
