import io, sys

path = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\core\main.cpp"
data = open(path, "rb").read()
orig = data

def rep(old, new, count=1):
    global data
    assert data.count(old) == count, (data.count(old), old[:80])
    data = data.replace(old, new, count)

# --- statics ---
rep(b"static bool waterTestHoldZ;\t// REVC_WATERTEST_POS: keep the given height\r\n",
    b"static bool waterTestHoldZ;\t// REVC_WATERTEST_POS: keep the given height\r\n"
    b"static bool waterTestPitchSet;\t// REVC_WATERTEST_PITCH: hold the camera pitch (degrees)\r\n"
    b"static float waterTestPitch;\r\n"
    b"static bool waterTestLiftSet;\t// REVC_WATERTEST_LIFT: slow ascent (m/s)\r\n"
    b"static float waterTestLiftRate;\r\n"
    b"static float waterTestLiftStartZ;\r\n")

# --- env parsing, after the HOUR block ---
anchor = (b"\t\t\twaterTestDayPhase = true;\r\n"
          b"\t\t\tWaterAutoTestLog(\"HOUR clock=%02d:00\", h);\r\n"
          b"\t\t}\r\n")
assert data.count(anchor) == 1
add = anchor + (b"\t\tconst char *pitch = getenv(\"REVC_WATERTEST_PITCH\");\r\n"
                b"\t\tif (pitch != nil){\r\n"
                b"\t\t\twaterTestPitch = DEGTORAD(float(atof(pitch)));\r\n"
                b"\t\t\twaterTestPitchSet = true;\r\n"
                b"\t\t\tWaterAutoTestLog(\"PITCH alpha=%.1fdeg\", RADTODEG(waterTestPitch));\r\n"
                b"\t\t}\r\n"
                b"\t\tconst char *lift = getenv(\"REVC_WATERTEST_LIFT\");\r\n"
                b"\t\tif (lift != nil && atof(lift) > 0.0){\r\n"
                b"\t\t\twaterTestLiftRate = float(atof(lift));\r\n"
                b"\t\t\twaterTestLiftStartZ = ped->GetPosition().z;\r\n"
                b"\t\t\twaterTestLiftSet = true;\r\n"
                b"\t\t\tWaterAutoTestLog(\"LIFT rate=%.2f startZ=%.1f\", waterTestLiftRate, waterTestLiftStartZ);\r\n"
                b"\t\t}\r\n")
data = data.replace(anchor, add, 1)

# --- per-frame pitch + lift ---
anchor = b"\tuint32 elapsed = CTimer::GetTimeInMilliseconds() - waterTestGameStart;\r\n"
assert data.count(anchor) == 1
add = anchor + (b"\r\n"
                b"\tif (waterTestPitchSet)\r\n"
                b"\t\tTheCamera.Cams[TheCamera.ActiveCam].Alpha = waterTestPitch;\r\n"
                b"\tif (waterTestLiftSet){\r\n"
                b"\t\tgPlayerFlyAutoTargetZ = waterTestLiftStartZ + waterTestLiftRate*elapsed*0.001f;\r\n"
                b"\t\tgPlayerFlyAutoLift = 1;\r\n"
                b"\t}\r\n")
data = data.replace(anchor, add, 1)

# --- shot log with ped/cam position ---
old = b"\t\tWaterAutoTestLog(\"SHOT_REQUEST %d at %ums fps=%.1f\", index + 1, elapsed, FramesPerSecond);\r\n"
assert data.count(old) == 1
new = (b"\t\tWaterAutoTestLog(\"SHOT_REQUEST %d at %ums fps=%.1f ped=(%.1f %.1f %.1f) cam=(%.1f %.1f %.1f)\",\r\n"
       b"\t\t\tindex + 1, elapsed, FramesPerSecond,\r\n"
       b"\t\t\tped->GetPosition().x, ped->GetPosition().y, ped->GetPosition().z,\r\n"
       b"\t\t\tTheCamera.GetPosition().x, TheCamera.GetPosition().y, TheCamera.GetPosition().z);\r\n")
data = data.replace(old, new, 1)

assert data != orig
open(path, "wb").write(data)
print("patched, delta", len(data) - len(orig))
