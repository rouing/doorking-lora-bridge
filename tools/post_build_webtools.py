"""PlatformIO post-build script to create an ESP Web Tools merged image + manifest."""

import json
import os
import re
import subprocess

Import("env")  # noqa: F821


MERGED_BIN_NAME = "dks-rs232-usb-bridge-merged.bin"
MANIFEST_NAME = "manifest.json"
APP_NAME = "DKS RS-232 USB Bridge"
CHIP_FAMILY = "ESP32-S3"


def read_firmware_version(project_dir):
    proto_path = os.path.join(project_dir, "src", "bridge_proto.h")
    try:
        with open(proto_path, "r", encoding="utf-8") as fh:
            content = fh.read()
        match = re.search(r'#define\s+BRIDGE_FIRMWARE_VERSION\s+"([^"]+)"', content)
        if match:
            return match.group(1)
    except OSError:
        pass
    return "1.0.0"


def find_esptool_cmd(pio_env):
    python_exe = pio_env.subst("$PYTHONEXE")
    platform = pio_env.PioPlatform()
    esptool_dir = platform.get_package_dir("tool-esptoolpy")
    if esptool_dir:
        candidate = os.path.join(esptool_dir, "esptool.py")
        if os.path.isfile(candidate):
            return [python_exe, candidate]
    return [python_exe, "-m", "esptool"]


def build_webtools_artifacts(source, target, env):  # noqa: A002
    project_dir = env.subst("$PROJECT_DIR")
    build_dir = env.subst("$BUILD_DIR")
    app_bin = str(target[0]) if target else env.subst("$BUILD_DIR/${PROGNAME}.bin")

    bootloader_bin = os.path.join(build_dir, "bootloader.bin")
    partitions_bin = os.path.join(build_dir, "partitions.bin")
    ota_data_bin = os.path.join(build_dir, "ota_data_initial.bin")

    flash_segments = []
    if os.path.isfile(bootloader_bin):
        flash_segments.extend(["0x0", bootloader_bin])
    if os.path.isfile(partitions_bin):
        flash_segments.extend(["0x8000", partitions_bin])
    if os.path.isfile(ota_data_bin):
        flash_segments.extend(["0xf000", ota_data_bin])
    flash_segments.extend(["0x20000", app_bin])

    dist_dir = os.path.join(project_dir, "dist")
    os.makedirs(dist_dir, exist_ok=True)
    merged_path = os.path.join(dist_dir, MERGED_BIN_NAME)

    cmd = (
        find_esptool_cmd(env)
        + [
            "--chip",
            "esp32s3",
            "merge_bin",
            "-o",
            merged_path,
            "--flash_mode",
            "qio",
            "--flash_size",
            "16MB",
        ]
        + flash_segments
    )

    print("[webtools] Generating merged binary:", merged_path)
    subprocess.check_call(cmd)

    version = read_firmware_version(project_dir)
    manifest = {
        "name": APP_NAME,
        "version": version,
        "builds": [
            {
                "chipFamily": CHIP_FAMILY,
                "parts": [
                    {
                        "path": MERGED_BIN_NAME,
                        "offset": 0,
                    }
                ],
            }
        ],
    }

    manifest_path = os.path.join(dist_dir, MANIFEST_NAME)
    with open(manifest_path, "w", encoding="utf-8") as fh:
        json.dump(manifest, fh, indent=2)
        fh.write("\n")

    print("[webtools] Wrote ESP Web Tools manifest:", manifest_path)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", build_webtools_artifacts)  # noqa: F821
