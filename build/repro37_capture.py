import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-37", "bin", "reVC.exe")
LOG = os.path.join(GAME_DIR, "reVC-beach-event.log")

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32
WM_CLOSE = 0x0010
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
VK_RETURN = 0x0D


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


def focus(hwnd):
    user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.BringWindowToTop(hwnd)
    fg = user32.GetForegroundWindow()
    tid_fg = user32.GetWindowThreadProcessId(fg, None)
    tid_me = kernel32.GetCurrentThreadId()
    user32.AttachThreadInput(tid_me, tid_fg, True)
    ok = user32.SetForegroundWindow(hwnd)
    ok2 = user32.SetActiveWindow(hwnd)
    user32.AttachThreadInput(tid_me, tid_fg, False)
    print("focus hwnd=%s fg_before=%s set=%s active=%s fg_after=%s" %
          (hwnd, fg, ok, ok2, user32.GetForegroundWindow()))


def press_enter(hwnd):
    user32.PostMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0x001C0001)
    time.sleep(0.08)
    user32.PostMessageW(hwnd, WM_KEYUP, VK_RETURN, 0xC01C0001)
    time.sleep(0.3)


def log_size():
    try:
        return os.path.getsize(LOG)
    except OSError:
        return -1


for name in os.listdir(GAME_DIR):
    if name.startswith("beach_sprite_") and name.endswith(".png"):
        try:
            os.remove(os.path.join(GAME_DIR, name))
        except OSError:
            pass
for name in ("reVC-assert.log",):
    p = os.path.join(GAME_DIR, name)
    if os.path.exists(p):
        os.remove(p)

print("log size before", log_size())
env = dict(os.environ)
env["REVC_CROWD_ATLAS_DUMP"] = "1"
proc = subprocess.Popen([EXE], cwd=GAME_DIR, env=env)
print("pid", proc.pid)
time.sleep(12)
wins = windows_for_pid(proc.pid)
print("windows", wins)
game = [h for h, t in wins if "Vice City" in t]
if game:
    hwnd = game[0]
    focus(hwnd)
    press_enter(hwnd)
    time.sleep(3)
    press_enter(hwnd)
    time.sleep(3)
    press_enter(hwnd)
    print("sent start keys")
else:
    print("game window not found")

for i in range(5):
    time.sleep(10)
    print("t+%ds alive=%s logsize=%d" % (10 * (i + 1), proc.poll() is None, log_size()))
    if proc.poll() is not None:
        break

try:
    with open(LOG, "rb") as f:
        f.seek(max(0, log_size() - 4000))
        data = f.read()
    print("log tail:")
    print(data.decode("gbk", "replace"))
except OSError as e:
    print("log error", e)

assertlog = os.path.join(GAME_DIR, "reVC-assert.log")
if os.path.exists(assertlog):
    print("ASSERT LOG:")
    with open(assertlog, "rb") as f:
        print(f.read()[-8000:].decode("latin1", "replace"))

print("sprites:")
for name in sorted(os.listdir(GAME_DIR)):
    if name.startswith("beach_sprite_") and name.endswith(".png"):
        print(" ", name, os.path.getsize(os.path.join(GAME_DIR, name)))

for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=20))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")
