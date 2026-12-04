import os
import shutil
import winreg

print("msbuild on PATH:", shutil.which("msbuild"))
print("cl on PATH:", shutil.which("cl"))
print("dotnet on PATH:", shutil.which("dotnet"))

for key in (r"SOFTWARE\Microsoft\VisualStudio\SxS\VS7",
            r"SOFTWARE\WOW6432Node\Microsoft\VisualStudio\SxS\VS7",
            r"SOFTWARE\Microsoft\VisualStudio\Setup",
            r"SOFTWARE\WOW6432Node\Microsoft\VisualStudio\Setup"):
    for hive in (winreg.HKEY_LOCAL_MACHINE,):
        try:
            with winreg.OpenKey(hive, key) as k:
                n = winreg.QueryInfoKey(k)[1]
                print(key, "->")
                for i in range(n):
                    name, val, _ = winreg.EnumValue(k, i)
                    print("   ", name, "=", val)
        except OSError:
            print(key, "-> (missing)")

for p in (r"C:\Program Files\Microsoft Visual Studio",
          r"C:\Program Files (x86)\Microsoft Visual Studio",
          r"C:\Program Files\Microsoft Visual Studio\2022",
          r"D:\Microsoft Visual Studio",
          r"D:\Program Files\Microsoft Visual Studio",
          r"D:\VS",
          r"D:\BuildTools"):
    print(p, os.path.isdir(p))
    if os.path.isdir(p):
        print("   ", os.listdir(p)[:10])
