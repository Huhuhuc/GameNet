"""Produce a local source + Windows demo archive with an explicit file list."""
from pathlib import Path
import zipfile

root = Path(__file__).resolve().parents[1]
with zipfile.ZipFile(root/"GameNet-Portfolio.zip", "w", zipfile.ZIP_DEFLATED) as z:
    for folder in ("src","include","examples","tools","tests","scripts","data","docs","third_party",".github"):
        for p in sorted((root/folder).rglob("*")):
            if p.is_file() and "__pycache__" not in p.parts:
                z.write(p,Path("GameNet")/p.relative_to(root))
    for item in ("README.md","THIRD_PARTY_NOTICES.md","CMakeLists.txt","run.ps1","观战.cmd",
                 "Dockerfile",".dockerignore",".gitignore","requirements-services.txt",
                 "build/scene_server.exe","build/replay.exe","build/pve-final.gn"):
        z.write(root/item, "GameNet/"+item)
