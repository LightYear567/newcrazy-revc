"""Minimal dbghelp smoke test: can we resolve symbols from a given exe/pdb?"""
import ctypes
import ctypes.wintypes as wt
import sys


class SYMBOL_INFO(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.ULONG), ("TypeIndex", wt.ULONG),
        ("Reserved", ctypes.c_ulonglong * 2), ("Index", wt.ULONG), ("Size", wt.ULONG),
        ("ModBase", ctypes.c_ulonglong), ("Flags", wt.ULONG), ("Value", ctypes.c_ulonglong),
        ("Address", ctypes.c_ulonglong), ("Register", wt.ULONG), ("Scope", wt.ULONG),
        ("Tag", wt.ULONG), ("NameLen", wt.ULONG), ("MaxNameLen", wt.ULONG),
        ("Name", ctypes.c_char * 2001),
    ]


class IMAGEHLP_MODULE64(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.DWORD), ("BaseOfImage", ctypes.c_ulonglong),
        ("ImageSize", wt.DWORD), ("TimeDateStamp", wt.DWORD), ("CheckSum", wt.DWORD),
        ("NumSyms", wt.DWORD), ("SymType", wt.DWORD), ("ModuleName", ctypes.c_char * 32),
        ("ImageName", ctypes.c_char * 256), ("LoadedImageName", ctypes.c_char * 256),
        ("LoadedPdbName", ctypes.c_char * 256), ("CVSig", wt.DWORD), ("CVData", ctypes.c_char * 780),
        ("PdbSig", wt.DWORD), ("PdbSig70", ctypes.c_byte * 16), ("PdbAge", wt.DWORD),
        ("PdbUnmatched", wt.BOOL), ("DbgUnmatched", wt.BOOL), ("LineNumbers", wt.BOOL),
        ("GlobalSymbols", wt.BOOL), ("TypeInfo", wt.BOOL), ("SourceIndexed", wt.BOOL),
        ("Publics", wt.BOOL), ("MachineType", wt.DWORD), ("Reserved", wt.DWORD),
    ]


exe = sys.argv[1]
base_wanted = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
dbg = ctypes.WinDLL("dbghelp.dll")
dbg.SymSetOptions(0x02 | 0x04 | 0x10 | 0x80000000)  # UNDNAME|DEFERRED|LOAD_LINES|DEBUG
proc = ctypes.windll.kernel32.GetCurrentProcess()
dbg.SymSetSearchPath.argtypes = [wt.HANDLE, ctypes.c_char_p]
import os
dbg.SymInitialize(ctypes.c_void_p(proc), os.path.dirname(exe).encode(), False)
dbg.SymLoadModuleEx.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.c_char_p, ctypes.c_char_p,
                                ctypes.c_ulonglong, wt.DWORD, ctypes.c_void_p, wt.DWORD]
dbg.SymLoadModuleEx.restype = ctypes.c_ulonglong
base = dbg.SymLoadModuleEx(ctypes.c_void_p(proc), None, exe.encode(), None, base_wanted, 0, None, 0)
print("load base =", hex(base), "err =", ctypes.GetLastError())
mi = IMAGEHLP_MODULE64()
mi.SizeOfStruct = ctypes.sizeof(IMAGEHLP_MODULE64)
dbg.SymGetModuleInfo64.argtypes = [wt.HANDLE, ctypes.c_ulonglong, ctypes.POINTER(IMAGEHLP_MODULE64)]
ok = dbg.SymGetModuleInfo64(ctypes.c_void_p(proc), base, ctypes.byref(mi))
print("moduleinfo ok=%d SymType=%d NumSyms=%d pdbUnmatched=%d loadedPdb=%s" %
      (ok, mi.SymType, mi.NumSyms, mi.PdbUnmatched, mi.LoadedPdbName.decode("mbcs", "replace")))
info = SYMBOL_INFO()
info.SizeOfStruct = ctypes.sizeof(SYMBOL_INFO)
info.MaxNameLen = 2000
dbg.SymFromName.argtypes = [wt.HANDLE, ctypes.c_char_p, ctypes.POINTER(SYMBOL_INFO)]
for name in (b"WinMain", b"main", b"Idle", b"CBeachNightlife::Update"):
    if dbg.SymFromName(ctypes.c_void_p(proc), name, ctypes.byref(info)):
        print("SymFromName %-30s -> %016X %s" % (name.decode(), info.Address, info.Name.decode()))
    else:
        print("SymFromName %-30s -> FAILED" % name.decode())
