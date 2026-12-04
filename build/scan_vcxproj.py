import re

d = open(r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\build\reVC.vcxproj", "rb").read().decode("utf-8", "replace")
incs = re.findall(r'<ClCompile Include="([^"]+)"', d)
print("total ClCompile:", len(incs))
print("d3d/librw sources in project:")
for i in incs:
    if "d3d" in i.lower() or "librw" in i.lower():
        print("  ", i)
print("--- first include dirs ---")
for m in re.findall(r"<AdditionalIncludeDirectories>([^<]*)</AdditionalIncludeDirectories>", d)[:3]:
    print(m[:500])
print("--- additional libs ---")
for m in re.findall(r"<AdditionalDependencies>([^<]*)</AdditionalDependencies>", d)[:3]:
    print(m[:500])
