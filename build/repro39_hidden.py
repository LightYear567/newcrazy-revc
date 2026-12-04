import ctypes
import ctypes.wintypes as wt
import os
import time

GAME_DIR = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
EXE = os.path.join(GAME_DIR, "build", "hunter-flight-test-20261102-39", "bin", "reVC.exe")
LOG = os.path.join(GAME_DIR, "reVC-beach-event.log")
DIAG = os.path.join(GAME_DIR, "beachtest-diag.log")
ASSERT = os.path.join(GAME_DIR, "reVC-assert.log")
DESKTOP = "revc_hidden_test"

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32

for path in (LOG,):
    if os.path.exists(path):
        try:
            os.replace(path, path + ".prev")
        except OSError:
            pass


class STARTUPINFO(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR),
        ("lpTitle", wt.LPWSTR), ("dwX", wt.DWORD), ("dwY", wt.DWORD),
        ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD),
        ("dwXCountChars", wt.DWORD), ("dwYCountChars", wt.DWORD),
        ("dwFillAttribute", wt.DWORD), ("dwFlags", wt.DWORD),
        ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD),
        ("lpReserved2", ctypes.c_void_p),
        ("hStdInput", wt.HANDLE), ("hStdOutput", wt.HANDLE), ("hStdError", wt.HANDLE),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE),
                ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD)]


def make_env(extra):
    env = dict(os.environ)
    env.update(extra)
    block = "".join("%s=%s\0" % (k, v) for k, v in env.items() if not k.startswith("=")) + "\0"
    return ctypes.create_unicode_buffer(block)


def desktop_windows(hdesk):
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def cb(hwnd, lparam):
        found.append(hwnd)
        return True

    user32.EnumDesktopWindows(hdesk, cb, 0)
    return found


hdesk = user32.CreateDesktopW(DESKTOP, None, None, 0, 0x10000000, None)
print("desktop", hdesk, flush=True)
if not hdesk:
    raise SystemExit("CreateDesktop failed")

si = STARTUPINFO()
si.cb = ctypes.sizeof(si)
si.lpDesktop = DESKTOP
pi = PROCESS_INFORMATION()
env = make_env({"REVC_CROWD_ATLAS_DUMP": "1", "REVC_BEACH_WINDOW": "1"})
cmd = ctypes.create_unicode_buffer('"%s" -beachtest' % EXE)
ok = kernel32.CreateProcessW(None, cmd, None, None, False, 0, env, GAME_DIR,
                             ctypes.byref(si), ctypes.byref(pi))
print("CreateProcess", ok, "pid", pi.dwProcessId, flush=True)
if not ok:
    raise SystemExit("CreateProcess failed")

start = time.time()
alive = True
while time.time() - start < 200:
    time.sleep(5)
    alive = kernel32.WaitForSingleObject(pi.hProcess, 0) == 0x102
    try:
        size = os.path.getsize(LOG)
    except OSError:
        size = -1
    try:
        with open(LOG, "rb") as f:
            text = f.read().decode("gbk", "replace")
    except OSError:
        text = ""
    print("t+%03ds alive=%s beach=%d" % (time.time() - start, alive, size), flush=True)
    if not alive:
        break
    if "sun300=" in text and text.count("| peds area=") >= 8:
        break

try:
    with open(LOG, "rb") as f:
        lines = f.read().decode("gbk", "replace").splitlines()
except OSError:
    lines = []
print("=== telemetry ===")
tele = [l for l in lines if "| peds area=" in l]
for line in tele:
    print(line)
max_sun300 = max_special = 0
for line in tele:
    try:
        f = dict(p.split("=") for p in line.split("|")[1].strip().split() if "=" in p)
        max_sun300 = max(max_sun300, int(f.get("sun300", 0)))
        max_special = max(max_special, int(f.get("special", 0)))
    except Exception:
        pass
print("MAX sun300=%d special=%d" % (max_sun300, max_special))
print("=== atlas ===")
for line in lines:
    if "atlas" in line or "crowd built" in line:
        print(line)

for hwnd in desktop_windows(hdesk):
    user32.PostMessageW(hwnd, 0x0010, 0, 0)
time.sleep(3)
kernel32.TerminateProcess(pi.hProcess, 0)
kernel32.CloseHandle(pi.hProcess)
kernel32.CloseHandle(pi.hThread)
user32.CloseDesktop(hdesk)
print("done")
