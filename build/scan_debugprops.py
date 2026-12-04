import re

d = open(r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\build\reVC.vcxproj", "rb").read().decode("utf-8", "replace")
# find the Debug win-amd64-librw_d3d9-oal|x64 property group
for key in ("LocalDebuggerCommand", "LocalDebuggerWorkingDirectory", "LocalDebuggerCommandArguments",
            "OutDir", "TargetName", "TargetExt", "IntDir"):
    vals = re.findall(r"<%s>([^<]*)</%s>" % (key, key), d)
    print("%-32s %s" % (key, sorted(set(vals))[:6]))
