#!/usr/bin/env python3
"""Publish the firmware just built as an OTA file for the phone app.

Run after `idf.py build` (or use --build). It checks that the image really contains PROJECT_VER, then writes
  firmware/esp32p4_mipi_test-<version>.bin   the application image to send over BLE (protocol v3, docs/BLE_PROTOCOL.md)
  firmware/latest.json                       version, size, CRC-32 (the value of the BLE BEGIN command), SHA-256 and download URLs
The app downloads latest.json, compares "version" with the Firmware Revision read from the caliper, then downloads "url".
With --publish the two files are also committed and pushed to the public caliper-app repository (folder firmware/), which is where the phone
app reads them: the raw GitHub URLs below then work. Nothing is pushed to the firmware repository (firmware/ is git-ignored there).
"""
import hashlib, json, os, re, struct, subprocess, sys, zlib, datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = "LucasTravail/caliper-app"
RAW = f"https://raw.githubusercontent.com/{REPO}/main/firmware/"

if "--build" in sys.argv:
    subprocess.check_call(["idf.py", "-DCCACHE_ENABLE=0", "build", "--", "-j2"], cwd=ROOT, shell=True)

ver = re.search(r'set\(PROJECT_VER "([^"]+)"\)', open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8-sig").read()).group(1)
src = os.path.join(ROOT, "build", "esp32p4_mipi_test.bin")
data = open(src, "rb").read()
magic, = struct.unpack_from("<I", data, 0x20)                      # esp_app_desc_t follows the 24-byte image header + 8-byte segment header
if magic != 0xABCD5432:
    sys.exit("not an application image (no app descriptor)")
built = data[0x30:0x50].split(b"\0")[0].decode()
if built != ver:
    sys.exit(f"build/ contains version {built} but CMakeLists.txt says {ver}: rebuild first")

name = f"esp32p4_mipi_test-{ver}.bin"
os.makedirs(os.path.join(ROOT, "firmware"), exist_ok=True)
open(os.path.join(ROOT, "firmware", name), "wb").write(data)
info = {
    "version": ver,
    "file": name,
    "url": RAW + name,
    "size": len(data),
    "crc32": zlib.crc32(data) & 0xFFFFFFFF,
    "crc32_hex": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}",
    "sha256": hashlib.sha256(data).hexdigest(),
    "hardware": "V07",
    "date": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
    "note": "application image only (not bootloader / partition table); send it with the BLE OTA protocol v3",
}
open(os.path.join(ROOT, "firmware", "latest.json"), "w", encoding="utf-8").write(json.dumps(info, indent=2) + "\n")
print(json.dumps(info, indent=2))
print("\nmanifest URL:", RAW + "latest.json")

if "--publish" in sys.argv:
    import shutil, tempfile
    tmp = tempfile.mkdtemp(prefix="caliper-app-")
    run = lambda *a: subprocess.check_call(a, cwd=tmp)
    subprocess.check_call(["git", "clone", "-q", "--depth", "1", f"https://github.com/{REPO}.git", tmp])
    os.makedirs(os.path.join(tmp, "firmware"), exist_ok=True)
    for f in (name, "latest.json"):
        shutil.copy(os.path.join(ROOT, "firmware", f), os.path.join(tmp, "firmware", f))
    run("git", "add", "firmware")
    run("git", "commit", "-q", "-m", f"Firmware du Caliper {ver} (OTA)\n\nCo-Authored-By: Claude Sonnet 5.5 <noreply@anthropic.com>")
    run("git", "push", "-q", "origin", "HEAD:main")
    print("published:", RAW + "latest.json")
