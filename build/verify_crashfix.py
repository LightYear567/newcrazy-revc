"""Run the crash-fix build headless-windowed through the beach auto test and
report reference-pool headroom plus whether the process stayed alive."""
import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-40", "bin", "reVC.exe")
LOG = os.path.join(GAME_DIR, "reVC-beach-event.log")
CRASH = os.path.join(GAME_DIR, "reVC-crash.txt")
DIAG = os.path.join(GAME_DIR, "beachtest-diag.log")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010
VK_W, VK_A, VK_D = 0x57, 0x41, 0x44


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


def stamp(p):
    try:
        return os.path.getmtime(p), os.path.getsize(p)
    except OSError:
        return 0, 0


def key(vk, up=False):
    user32.keybd_event(vk, 0, 2 if up else 0, 0)


env = dict(os.environ)
env["REVC_BEACH_WINDOW"] = "1"
base_crash = stamp(CRASH)
if os.path.exists(DIAG):
    os.remove(DIAG)

proc = subprocess.Popen([EXE, "-beachtest"], cwd=GAME_DIR, env=env)
print("pid", proc.pid, "crash baseline", base_crash, flush=True)

# wait until the auto test has left the frontend
entered = False
for _ in range(90):
    time.sleep(2)
    if proc.poll() is not None:
        break
    try:
        txt = open(DIAG, "rb").read().decode("latin1")
    except OSError:
        txt = ""
    if "state=9" in txt or "state=8" in txt:
        entered = True
        break
print("entered playing:", entered, "alive:", proc.poll() is None, flush=True)

start = time.time()
cycle = 0
while proc.poll() is None and time.time() - start < 180:
    cycle += 1
    key(VK_W)
    key(VK_A if cycle % 2 else VK_D)
    for _ in range(6):
        time.sleep(1)
        if proc.poll() is not None:
            break
    key(VK_W, True)
    key(VK_A, True)
    key(VK_D, True)
    if proc.poll() is None:
        print("cycle", cycle, "alive", True, flush=True)
    time.sleep(6)

alive = proc.poll() is None
crash_after = stamp(CRASH)
print("alive_at_end:", alive, "crash_now:", crash_after, "baseline:", base_crash,
      "NEW CRASH" if crash_after != base_crash else "no new crash", flush=True)

for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=25))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code TIMEOUT_KILLED")

print("\n=== telemetry tail ===")
try:
    data = open(LOG, "rb").read()
    print(data[-2600:].decode("gbk", "replace"))
except OSError as e:
    print(e)

print("\n=== diag tail ===")
try:
    print(open(DIAG, "rb").read()[-600:].decode("latin1"))
except OSError as e:
    print(e)
