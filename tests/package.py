"""Makes the release zips in dist/ from the built programs. Usage: package.py [linux windows macos]"""
import os
import sys
import zipfile

os.makedirs("dist", exist_ok=True)
programs = {"linux": ("img2boot", "x86_64"), "windows": ("img2boot.exe", "x86_64"), "macos": ("img2boot", "universal")}
for system in sys.argv[1:] or ("linux", "windows"):
    program, cpu = programs[system]
    name = f"img2boot-{system}-{cpu}"
    with zipfile.ZipFile(f"dist/{name}.zip", "w", zipfile.ZIP_DEFLATED) as z:
        for file in (program, "README.md", "LICENSE"):
            info = zipfile.ZipInfo.from_file(file, f"{name}/{file}")
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o100755 if file == program else 0o100644) << 16
            with open(file, "rb") as f:
                z.writestr(info, f.read())
    print("dist/" + name + ".zip")
