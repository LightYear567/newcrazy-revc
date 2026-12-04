import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "reVC-HunterTest.exe")
CRASH = os.path.join(GAME_DIR, "reVC-crash.txt")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010


def crash_state():
    if not os.path.exists(CRASH):
        return None
    st = os.stat(CRASH)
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


before = crash_state()
proc = subprocess.Popen([EXE], cwd=GAME_DIR)
print("pid", proc.pid)
time.sleep(20)
print("alive_after_20s", proc.poll() is None)
print("windows", windows_for_pid(proc.pid))
for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    code = proc.wait(timeout=20)
    print("exit_code", code)
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")

after = crash_state()
print("crash_before", before)
print("crash_after", after)
print("crash_unchanged", before == after)
