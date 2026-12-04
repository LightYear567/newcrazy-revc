"""Check whether an exe/pdb pair actually matches and what dbghelp loaded."""
import ctypes
import ctypes.wintypes as wt
import os
import struct
import sys


def rva2off(data, rva):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    sec = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(nsec):
        off = sec + i * 40
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        if va <= rva < va + max(vsize, rawsize):
            return rva - va + rawptr
    return rva


def pe_codeview(path):
    data = open(path, "rb").read()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic == 0x20B:
        dd = opt + 112
    else:
        dd = opt + 96
    dbg_rva, dbg_size = struct.unpack_from("<II", data, dd + 6 * 8)
    off = rva2off(data, dbg_rva)
    out = []
    for _ in range(dbg_size // 28):
        typ = struct.unpack_from("<I", data, off + 12)[0]
        size = struct.unpack_from("<I", data, off + 16)[0]
        raw = struct.unpack_from("<I", data, off + 24)[0]  # PointerToRawData (file offset)
        if typ == 2:  # CODEVIEW
            sig = data[raw:raw + 4]
            if sig == b"RSDS":
                guid = data[raw + 4: raw + 20]
                age = struct.unpack_from("<I", data, raw + 20)[0]
                name = data[raw + 24: raw + 24 + size].split(b"\0")[0]
                out.append((guid, age, name.decode("mbcs", "replace")))
        off += 28
    return out


def pdb_guid(path):
    d = open(path, "rb").read()
    assert d[:32].startswith(b"Microsoft C/C++ MSF 7.00"), d[:32]
    pagesize, freepage, npages, dirsize, reserved = struct.unpack_from("<IIIII", d, 32)
    ndir = (dirsize + pagesize - 1) // pagesize
    pages = d[pagesize: pagesize + ndir * pagesize]
    nstreams, = struct.unpack_from("<I", pages, 0)
    print("  msf pagesize=%d dirsize=%d nstreams=%d" % (pagesize, dirsize, nstreams))
    sizes = struct.unpack_from("<%dI" % nstreams, pages, 4)
    off = 4 + 4 * nstreams
    streams = []
    for s in sizes:
        if s == 0xFFFFFFFF:
            streams.append([])
            continue
        n, = struct.unpack_from("<I", pages, off)
        off += 4
        plist = struct.unpack_from("<%dI" % n, pages, off)
        off += 4 * n
        streams.append(list(plist))
    # stream 1 = PDB info
    plist = streams[1]
    blob = b"".join(d[p * pagesize:(p + 1) * pagesize] for p in plist)
    ver, sig, age = struct.unpack_from("<III", blob, 0)
    guid = blob[12:28]
    return guid, age, ver


class IMAGEHLP_MODULE64(ctypes.Structure):
    _fields_ = [
        ("SizeOfStruct", wt.DWORD),
        ("BaseOfImage", ctypes.c_ulonglong),
        ("ImageSize", wt.DWORD),
        ("TimeDateStamp", wt.DWORD),
        ("CheckSum", wt.DWORD),
        ("NumSyms", wt.DWORD),
        ("SymType", wt.DWORD),
        ("ModuleName", ctypes.c_char * 32),
        ("ImageName", ctypes.c_char * 256),
        ("LoadedImageName", ctypes.c_char * 256),
        ("LoadedPdbName", ctypes.c_char * 256),
        ("CVSig", wt.DWORD),
        ("CVData", ctypes.c_char * 780),
        ("PdbSig", wt.DWORD),
        ("PdbSig70", ctypes.c_byte * 16),
        ("PdbAge", wt.DWORD),
        ("PdbUnmatched", wt.BOOL),
        ("DbgUnmatched", wt.BOOL),
        ("LineNumbers", wt.BOOL),
        ("GlobalSymbols", wt.BOOL),
        ("TypeInfo", wt.BOOL),
        ("SourceIndexed", wt.BOOL),
        ("Publics", wt.BOOL),
        ("MachineType", wt.DWORD),
        ("Reserved", wt.DWORD),
    ]


exe, pdb = sys.argv[1], sys.argv[2]
print("exe codeview:")
for guid, age, name in pe_codeview(exe):
    print("  guid=%s age=%d name=%s" % (guid.hex().upper(), age, name))
print("pdb:")
g, a, ver = pdb_guid(pdb)
print("  guid=%s age=%d ver=%08X" % (g.hex().upper(), a, ver))

dbg = ctypes.WinDLL("dbghelp.dll")
dbg.SymSetOptions(2 | 4 | 0x10)
proc = ctypes.windll.kernel32.GetCurrentProcess()
dbg.SymInitialize(proc, os.path.dirname(exe).encode(), False)
base = dbg.SymLoadModuleEx(wt.HANDLE(proc), None, exe.encode(), None, 0, 0, None, 0)
print("SymLoadModuleEx ->", hex(base))
mi = IMAGEHLP_MODULE64()
mi.SizeOfStruct = ctypes.sizeof(IMAGEHLP_MODULE64)
ok = dbg.SymGetModuleInfo64(wt.HANDLE(proc), base, ctypes.byref(mi))
print("SymGetModuleInfo64 ->", ok, "SymType=", mi.SymType, "PdbUnmatched=", mi.PdbUnmatched,
      "pdb=", mi.LoadedPdbName.decode("mbcs", "replace"))
