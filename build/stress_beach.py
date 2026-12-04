import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-36", "bin", "reVC.exe")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010
VK_RETURN = 0x0D
VK_W = 0x57
VK_A = 0x41
VK_D = 0x44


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


def key(vk, up=False):
    user32.keybd_event(vk, 0, 2 if up else 0, 0)


def tap(vk):
    key(vk)
    time.sleep(0.05)
    key(vk, True)


def crash_stamp():
    p = os.path.join(GAME_DIR, "reVC-crash.txt")
    try:
        return os.path.getmtime(p), os.path.getsize(p)
    except OSError:
        return 0, 0


proc = subprocess.Popen([EXE], cwd=GAME_DIR)
print("pid", proc.pid)
time.sleep(8)
wins = windows_for_pid(proc.pid)
game = [h for h, t in wins if "Vice City" in t]
if game:
    user32.SetForegroundWindow(game[0])
    time.sleep(1)
    tap(VK_RETURN)
    time.sleep(2)
    tap(VK_RETURN)
    print("started new game")
else:
    print("no game window")

base_crash = crash_stamp()
print("crash baseline", base_crash)
start = time.time()
cycle = 0
alive = True
while time.time() - start < 210:
    cycle += 1
    key(VK_W)
    key(VK_A if cycle % 2 else VK_D)
    for _ in range(8):
        time.sleep(1)
        if proc.poll() is not None:
            alive = False
            break
    key(VK_W, True)
    key(VK_A, True)
    key(VK_D, True)
    if not alive:
        break
    print("cycle", cycle, "alive", proc.poll() is None, flush=True)
    time.sleep(12)

print("alive_at_end", proc.poll() is None)
print("crash_now", crash_stamp(), "baseline", base_crash)
for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=20))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")
print("log tail:")
try:
    with open(os.path.join(GAME_DIR, "reVC-beach-event.log"), "rb") as f:
        print(f.read()[-1500:].decode("gbk", "replace"))
except OSError as e:
    print(e)
