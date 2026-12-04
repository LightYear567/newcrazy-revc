import os
os.chdir(r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC")
p = os.path.join("build", "reVC.vcxproj")
raw = open(p, "rb").read()
bom = raw.startswith(b"\xef\xbb\xbf")
text = raw.decode("utf-8-sig")
nl = "\r\n" if "\r\n" in text else "\n"

h = '    <ClInclude Include="..' + chr(92) + 'src' + chr(92) + 'render' + chr(92) + 'ToonShade3D.h" />'
c = '    <ClCompile Include="..' + chr(92) + 'src' + chr(92) + 'render' + chr(92) + 'ToonShade3D.cpp" />'
assert text.count(h) == 1, ("include", text.count(h))
assert text.count(c) == 1, ("compile", text.count(c))

text = text.replace(h, h + nl + h.replace("ToonShade3D.h", "ToonChar3D.h"))
text = text.replace(c, c + nl + c.replace("ToonShade3D.cpp", "ToonChar3D.cpp"))
open(p, "wb").write(text.encode("utf-8-sig" if bom else "utf-8"))
print("patched", p, "bom=", bom, "crlf=", nl == "\r\n")
