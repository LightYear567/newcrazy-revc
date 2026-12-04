p = r'D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\core\main.cpp'
b = open(p, 'rb').read()

old = b'static bool waterTestFaceSun;\r\n'
assert b.count(old) == 1
b = b.replace(old, old + b'static bool waterTestHoldZ;\t// REVC_WATERTEST_POS: keep the given height\r\n')

anchor = b'\t\tconst char *face = getenv("REVC_WATERTEST_FACE");\r\n'
assert b.count(anchor) == 1
pos_hook = (b'\t\tconst char *explicitPos = getenv("REVC_WATERTEST_POS");\r\n'
            b'\t\tif (explicitPos != nil){\r\n'
            b'\t\t\tfloat px, py, pz;\r\n'
            b'\t\t\tif (sscanf(explicitPos, "%f,%f,%f", &px, &py, &pz) == 3){\r\n'
            b'\t\t\t\tped->Teleport(CVector(px, py, pz));\r\n'
            b'\t\t\t\twaterTestHoldZ = true;\r\n'
            b'\t\t\t\tWaterAutoTestLog("POS teleport=(%.1f %.1f %.1f)", px, py, pz);\r\n'
            b'\t\t\t}\r\n'
            b'\t\t}\r\n')
b = b.replace(anchor, pos_hook + anchor)

old2 = b'\tgPlayerFlyMode = 1;\r\n\tgPlayerFlyAutoLift = 1;\r\n\tif (waterTestFaceSun){'
assert b.count(old2) == 1
b = b.replace(old2, b'\tgPlayerFlyMode = 1;\r\n\tgPlayerFlyAutoLift = waterTestHoldZ ? 0 : 1;\r\n\tif (waterTestFaceSun){')

open(p, 'wb').write(b)
print('ok')
