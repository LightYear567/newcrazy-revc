import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-36", "bin", "reVC.exe")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010
VK_RETURN = 0x0D
VK_F11 = 0x7A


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


def press_key(vk):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(0.05)
    user32.keybd_event(vk, 0, 2, 0)


proc = subprocess.Popen([EXE], cwd=GAME_DIR)
print("pid", proc.pid)
time.sleep(8)
wins = windows_for_pid(proc.pid)
game = [h for h, t in wins if "Vice City" in t]
if game:
    user32.SetForegroundWindow(game[0])
    time.sleep(1)
    press_key(VK_RETURN)
    time.sleep(2)
    press_key(VK_RETURN)
    print("sent start keys")
time.sleep(35)
press_key(VK_F11)
print("sent F11")
time.sleep(4)
for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=20))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")
shots = [n for n in os.listdir(GAME_DIR) if n.startswith("screen_") and n.endswith(".png")]
shots.sort(key=lambda n: os.path.getmtime(os.path.join(GAME_DIR, n)))
print("latest screenshots:")
for n in shots[-3:]:
    print(" ", n, os.path.getsize(os.path.join(GAME_DIR, n)))
