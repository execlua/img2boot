"""Makes the release zips in dist/ from the built programs."""
import os
import zipfile

os.makedirs("dist", exist_ok=True)
for system, program in (("linux", "img2boot"), ("windows", "img2boot.exe")):
    name = f"img2boot-{system}-x86_64"
    with zipfile.ZipFile(f"dist/{name}.zip", "w", zipfile.ZIP_DEFLATED) as z:
        for file in (program, "README.md", "LICENSE"):
            info = zipfile.ZipInfo.from_file(file, f"{name}/{file}")
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o100755 if file == program else 0o100644) << 16
            with open(file, "rb") as f:
                z.writestr(info, f.read())
    print("dist/" + name + ".zip")
