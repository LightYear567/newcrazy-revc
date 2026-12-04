"""Byte-level patches for the crash fixes (keeps the original file encoding).

Run with --check first; without the flag it rewrites the files (a .bak-crashfix
copy is written next to each one).
"""
import shutil
import sys

SRC = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src"

PATCHES = [
    # 1. Reference pool: the beach crowd keeps ~400 peds and 260 chat pairs alive,
    #    each chat pair registers two references. 800 slots run dry.
    (r"core\config.h",
     b"NUMCOLCACHELINKS = 50,\n\tNUMREFERENCES = 800,",
     b"NUMCOLCACHELINKS = 50,\n"
     b"\t// The beach crowd keeps ~400 extra peds alive and every chat pair registers\n"
     b"\t// two entity references. The stock 800 slots run dry; RegisterReference then\n"
     b"\t// fails silently and deleted peds leave dangling look/seek targets behind.\n"
     b"\tNUMREFERENCES = 4096,"),

    # 2a. SetLookFlag(angle) dropped the old entity without releasing its slot.
    (r"peds\Ped.cpp",
     b"\tif (m_lookTimer < CTimer::GetTimeInMilliseconds() || cancelPrevious) {\n"
     b"\t\tbIsLooking = true;\n"
     b"\t\tbIsRestoringLook = false;\n"
     b"\t\tm_fLookDirection = direction;\n"
     b"\t\tm_pLookTarget = nil;\n",
     b"\tif (m_lookTimer < CTimer::GetTimeInMilliseconds() || cancelPrevious) {\n"
     b"\t\t// Release the slot held by the previous target before dropping it,\n"
     b"\t\t// otherwise every retarget leaks one CReferences entry.\n"
     b"\t\tif (m_pLookTarget)\n"
     b"\t\t\tm_pLookTarget->CleanUpOldReference((CEntity**)&m_pLookTarget);\n"
     b"\t\tbIsLooking = true;\n"
     b"\t\tbIsRestoringLook = false;\n"
     b"\t\tm_fLookDirection = direction;\n"
     b"\t\tm_pLookTarget = nil;\n"),

    # 2b. Same leak in the entity overload.
    (r"peds\Ped.cpp",
     b"\t\tbIsLooking = true;\n"
     b"\t\tbIsRestoringLook = false;\n"
     b"\t\tm_pLookTarget = target;\n"
     b"\t\tm_pLookTarget->RegisterReference((CEntity**)&m_pLookTarget);\n",
     b"\t\t// Release the slot held by the previous target before overwriting it.\n"
     b"\t\tif (m_pLookTarget)\n"
     b"\t\t\tm_pLookTarget->CleanUpOldReference((CEntity**)&m_pLookTarget);\n"
     b"\t\tbIsLooking = true;\n"
     b"\t\tbIsRestoringLook = false;\n"
     b"\t\tm_pLookTarget = target;\n"
     b"\t\tm_pLookTarget->RegisterReference((CEntity**)&m_pLookTarget);\n"),

    # 3. Expose the number of free reference slots for the beach telemetry.
    (r"core\References.h",
     b"\tstatic void PruneAllReferencesInWorld(void);\n",
     b"\tstatic void PruneAllReferencesInWorld(void);\n"
     b"\tstatic int32 GetFreeCount(void);\n"),

    (r"core\References.cpp",
     b"void\nCReferences::PruneAllReferencesInWorld(void)",
     b"// Number of unused CReference slots; exposed for diagnostics only.\n"
     b"int32\nCReferences::GetFreeCount(void)\n"
     b"{\n"
     b"\tint32 n = 0;\n"
     b"\tfor(CReference *ref = pEmptyList; ref; ref = ref->next)\n"
     b"\t\tn++;\n"
     b"\treturn n;\n"
     b"}\n\n"
     b"void\nCReferences::PruneAllReferencesInWorld(void)"),

    # 4. Print refs=<free slots> in the beach telemetry line.
    (r"control\BeachNightlife.cpp",
     b'"stream=%d/%dMB low=%d caps ped=%d car=%d | step=%.1fms\\n",',
     b'"stream=%d/%dMB low=%d caps ped=%d car=%d refs=%d | step=%.1fms\\n",'),
    (r"control\BeachNightlife.cpp",
     b"\t\tms_bPedSpawnCapped, ms_bCarSpawnCapped,\r\n"
     b"\t\tCTimer::GetTimeStepNonClipped());",
     b"\t\tms_bPedSpawnCapped, ms_bCarSpawnCapped, CReferences::GetFreeCount(),\r\n"
     b"\t\tCTimer::GetTimeStepNonClipped());"),
]


def main():
    check = "--check" in sys.argv
    ok = True
    contents = {}
    for rel, old, new in PATCHES:
        path = SRC + "\\" + rel
        if path not in contents:
            contents[path] = open(path, "rb").read()
        data = contents[path]
        n = data.count(old)
        print("%-28s count=%d" % (rel, n))
        if n != 1:
            print("  !! anchor not unique/found")
            ok = False
            continue
        contents[path] = data.replace(old, new)
    if check:
        print("\nCHECK ONLY" if ok else "\nCHECK FAILED")
        return
    if not ok:
        print("\nrefusing to write: an anchor failed")
        return
    for path, data in contents.items():
        bak = path + ".bak-crashfix"
        if not __import__("os").path.exists(bak):
            shutil.copy2(path, bak)
        open(path, "wb").write(data)
        print("patched", path)


main()
