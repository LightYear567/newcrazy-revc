import ctypes
import os
import subprocess
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-38", "bin", "reVC.exe")
LOG = os.path.join(GAME_DIR, "reVC-beach-event.log")
DIAG = os.path.join(GAME_DIR, "beachtest-diag.log")
ASSERT = os.path.join(GAME_DIR, "reVC-assert.log")

user32 = ctypes.windll.user32
WM_CLOSE = 0x0010

for path, suffix in ((LOG, ".prev"), (DIAG, ".bak"), (ASSERT, ".bak")):
    if os.path.exists(path):
        try:
            os.replace(path, path + suffix)
        except OSError:
            pass


def size(path):
    try:
        return os.path.getsize(path)
    except OSError:
        return -1


def tail(path, n=12):
    try:
        with open(path, "rb") as f:
            data = f.read().decode("gbk", "replace")
        return "\n".join(data.splitlines()[-n:])
    except OSError:
        return "(none)"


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


env = dict(os.environ)
env["REVC_CROWD_ATLAS_DUMP"] = "1"
env["REVC_BEACH_WINDOW"] = "1"
start = time.time()
proc = subprocess.Popen([EXE, "-beachtest"], cwd=GAME_DIR, env=env)
print("pid", proc.pid, flush=True)

while time.time() - start < 180:
    time.sleep(2)
    alive = proc.poll() is None
    els = int(time.time() - start)
    wins = windows_for_pid(proc.pid)
    print("t+%03ds alive=%s beach=%d diag=%d assert=%d win=%s" %
          (els, alive, size(LOG), size(DIAG), size(ASSERT),
           ",".join(t for _, t in wins)), flush=True)
    if not alive:
        print("process exited", proc.returncode, flush=True)
        break
    if size(LOG) > 40000:
        break

print("=== diag tail ===")
print(tail(DIAG, 30))
print("=== beach tail ===")
print(tail(LOG, 8))
print("=== assert tail ===")
print(tail(ASSERT, 30))

for hwnd, title in windows_for_pid(proc.pid):
    user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
try:
    print("exit_code", proc.wait(timeout=15))
except subprocess.TimeoutExpired:
    proc.kill()
    print("exit_code", "TIMEOUT_KILLED")
