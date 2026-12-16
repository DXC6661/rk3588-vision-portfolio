"""Export the full RK3588 configuration of MHF_GimbalQt_RK3588 with Qt code generated on Windows."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[2]
stage = root / "build/rk-main/export"
tools = Path(os.environ.get("QT_ROOT", "D:/Qt/Qt5.13.2/5.13.2/msvc2017_64")) / "bin"

if stage.exists():
    shutil.rmtree(stage)
stage.mkdir(parents=True, exist_ok=True)

files = []
manifest = {}


def write(name, data, track_source=True):
    path = stage / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    files.append(name)
    if track_source:
        manifest[name] = hashlib.sha256(data).hexdigest()


source_files = [
    "MHF_GimbalQt.pro",
    "theme.qrc",
    "ports/rk3588/build-main.sh",
    "ports/rk3588/rk-cxx.sh",
    "ports/rk3588/convert_nanotrack_rknn.py",
    "ports/rk3588/bench_nanotrack_rknn.cpp",
    "src/main.cpp",
    "src/mainwindow.h",
    "src/mainwindow.cpp",
    "src/protocol.h",
    "src/protocol.cpp",
    "src/link.h",
    "src/link.cpp",
    "src/discovery.h",
    "src/discovery.cpp",
    "src/camerastream.h",
    "src/camerastream.cpp",
    "src/videocanvas.h",
    "src/videocanvas.cpp",
    "src/camerazoomcontroller.h",
    "src/camerazoomcontroller.cpp",
    "src/motorpipanel.h",
    "src/motorpipanel.cpp",
    "src/tracking/followcontroller.h",
    "src/tracking/followcontroller.cpp",
    "src/tracking/nanotrack_inference_engine.h",
    "src/tracking/nanotrack_tracker.h",
    "src/tracking/nanotrack_tracker.cpp",
    "src/tracking/nanotrack_rknn_session.h",
    "src/tracking/nanotrack_rknn_session.cpp",
    "src/tracking/trackingworker.h",
    "src/tracking/trackingworker.cpp",
    "firmware_reference/discovery_protocol.h",
    "firmware_reference/discovery_protocol.c",
    "firmware_reference/channel_delivery/mhf_channel.h",
]
qrc_assets = [item.text for item in ET.parse(root / "theme.qrc").iter("file")]

for name in source_files + qrc_assets:
    data = (root / name).read_bytes()
    if name.endswith((".sh", ".py")):
        data = data.replace(b"\r\n", b"\n")
    write(name, data, track_source=True)

moc_headers = [
    ("mainwindow.h", "src/mainwindow.h", "generated/moc_mainwindow.cpp"),
    ("videocanvas.h", "src/videocanvas.h", "generated/moc_videocanvas.cpp"),
    ("camerastream.h", "src/camerastream.h", "generated/moc_camerastream.cpp"),
    ("link.h", "src/link.h", "generated/moc_link.cpp"),
    ("discovery.h", "src/discovery.h", "generated/moc_discovery.cpp"),
    ("camerazoomcontroller.h", "src/camerazoomcontroller.h", "generated/moc_camerazoomcontroller.cpp"),
    ("tracking/trackingworker.h", "src/tracking/trackingworker.h", "generated/moc_trackingworker.cpp"),
]

(stage / "generated").mkdir(exist_ok=True)
for inc_name, hdr_path, dest in moc_headers:
    subprocess.run(
        [str(tools / "moc.exe"), "-DMHF_RK3588", "-Isrc", "-f", inc_name, hdr_path, "-o", dest],
        cwd=stage,
        check=True,
    )
    files.append(dest)

qrc_dest = "generated/qrc_theme.cpp"
subprocess.run(
    [str(tools / "rcc.exe"), "--format-version", "1", "theme.qrc", "-o", qrc_dest],
    cwd=stage,
    check=True,
)
files.append(qrc_dest)

archive = stage.parent / "MHF_GimbalQt-rk3588.tar"
with tarfile.open(archive, "w") as output:
    for name in files:
        output.add(stage / name, arcname=name)

manifest_path = stage.parent / "manifest.json"
manifest_path.write_text(
    json.dumps({"archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(), "sources": manifest}, indent=2, sort_keys=True),
    encoding="utf-8",
)
print(archive)
print(f"Packed {len(files)} entries ({len(manifest)} tracked sources). Manifest: {manifest_path}")
