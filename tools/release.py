#!/usr/bin/env python3
"""Package multi-variant (p4-eth + p4-wifi6 + p4-nano) ESP32-P4 release artifacts into dist/<version>/."""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
VARIANTS = ("p4-eth", "p4-wifi6", "p4-nano")

FORBIDDEN_FLAGS = (
    "CONFIG_DKS_BENCH_TRUST_TEST_CA=y",
    "CONFIG_MBEDTLS_CUSTOM_CERTIFICATE_BUNDLE=y",
)

VARIANT_REQUIRED_FLAGS = {
    "p4-eth": (
        "# CONFIG_DKS_ENABLE_WIRELESS is not set",
        'CONFIG_DKS_BOARD_VARIANT="p4-eth"',
    ),
    "p4-wifi6": (
        "CONFIG_DKS_ENABLE_WIRELESS=y",
        'CONFIG_DKS_BOARD_VARIANT="p4-wifi6"',
    ),
    "p4-nano": (
        "CONFIG_DKS_ENABLE_WIRELESS=y",
        "CONFIG_SLAVE_IDF_TARGET_ESP32C6=y",
        'CONFIG_DKS_BOARD_VARIANT="p4-nano"',
    ),
}

FLAG_PREFIXES = (
    "CONFIG_IDF_TARGET=",
    "CONFIG_ESP32P4_",
    "CONFIG_DKS_",
    "CONFIG_ESPTOOLPY_FLASH",
    "CONFIG_PARTITION_TABLE_",
    "CONFIG_SPIRAM",
    "CONFIG_ETH_USE_",
    "CONFIG_FREERTOS_HZ=",
    "CONFIG_ESP_TASK_WDT_",
    "CONFIG_MBEDTLS_",
    "CONFIG_NVS_",
    "CONFIG_BOOTLOADER_APP_ROLLBACK_",
    "CONFIG_SECURE_",
    "CONFIG_ESP_HOSTED_",
    "CONFIG_SLAVE_IDF_TARGET_",
    "CONFIG_WIFI_RMT_",
    "CONFIG_BT_",
)


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def read_nonempty_lines(path: str) -> list[str]:
    with open(path, "r", encoding="utf-8") as f:
        return [line.strip() for line in f if line.strip() and not line.strip().startswith("##")]


def validate_sdkconfig(variant: str, sdkconfig_path: str, required_flags: list[str]) -> list[str]:
    if not os.path.isfile(sdkconfig_path):
        sys.exit(f"error: missing sdkconfig for {variant}: {sdkconfig_path}")

    with open(sdkconfig_path, "r", encoding="utf-8") as f:
        lines = [line.rstrip("\n") for line in f]
    line_set = set(lines)

    missing = [flag for flag in required_flags if flag not in line_set]
    missing += [flag for flag in VARIANT_REQUIRED_FLAGS[variant] if flag not in line_set]
    forbidden = [flag for flag in FORBIDDEN_FLAGS if flag in line_set]

    if missing:
        sys.exit(f"error: [{variant}] missing required release flags:\n  " + "\n  ".join(missing))
    if forbidden:
        sys.exit(f"error: [{variant}] forbidden flags present:\n  " + "\n  ".join(forbidden))

    filtered = [
        line for line in lines
        if any(line.startswith(p) or line.startswith("# " + p) for p in FLAG_PREFIXES)
    ]
    return filtered


def main() -> int:
    parser = argparse.ArgumentParser(description="Package dual-variant ESP32-P4 release artifacts.")
    parser.add_argument(
        "--build-dir",
        default=None,
        help="Validate a specific build directory (e.g. build-bench-p4-eth) and refuse if forbidden flags are set.",
    )
    parser.add_argument(
        "--allow-unsigned-dev",
        action="store_true",
        help="Allow unsigned OTA images for local development even when CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y.",
    )
    args = parser.parse_args()

    version_path = os.path.join(ROOT_DIR, "version.txt")
    with open(version_path, "r", encoding="utf-8") as f:
        version = f.read().strip()
    if not version:
        sys.exit("error: version.txt is empty")

    required_flags = read_nonempty_lines(os.path.join(ROOT_DIR, "tools", "release-flags.txt"))

    if args.build_dir is not None:
        bdir = args.build_dir if os.path.isabs(args.build_dir) else os.path.join(ROOT_DIR, args.build_dir)
        sdkconfig_path = os.path.join(bdir, "sdkconfig")
        if not os.path.isfile(sdkconfig_path):
            sys.exit(f"error: missing sdkconfig in --build-dir: {sdkconfig_path}")
        with open(sdkconfig_path, "r", encoding="utf-8") as f:
            line_set = {line.rstrip("\n") for line in f}
        if "CONFIG_SLAVE_IDF_TARGET_ESP32C6=y" in line_set:
            variant = "p4-nano"
        elif "CONFIG_DKS_ENABLE_WIRELESS=y" in line_set:
            variant = "p4-wifi6"
        else:
            variant = "p4-eth"
        validate_sdkconfig(variant, sdkconfig_path, required_flags)
        print(f"Validated --build-dir {bdir} ({variant})")
        return 0

    dist_dir = os.path.join(ROOT_DIR, "dist", version)
    if os.path.exists(dist_dir):
        shutil.rmtree(dist_dir)
    os.makedirs(dist_dir, exist_ok=True)

    ota_manifest = {
        "version": version,
        "variants": {},
    }

    sign_keys = os.environ.get("DKS_OTA_SIGN_KEYS", "").strip()
    sign_script = os.path.join(ROOT_DIR, "tools", "sign-release.sh")

    for variant in VARIANTS:
        build_dir = os.path.join(ROOT_DIR, "build", variant)
        sdkconfig_path = os.path.join(build_dir, "sdkconfig")
        filtered_flags = validate_sdkconfig(variant, sdkconfig_path, required_flags)

        with open(sdkconfig_path, "r", encoding="utf-8") as f:
            sdkconfig_lines = {line.rstrip("\n") for line in f}
        signed_ota_required = "CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y" in sdkconfig_lines

        ota_src = os.path.join(build_dir, f"dks-bridge-{variant}.bin")
        merged_src = os.path.join(build_dir, f"dks-bridge-{variant}-merged.bin")
        for src in (ota_src, merged_src):
            if not os.path.isfile(src):
                sys.exit(f"error: missing build artifact: {src}")

        ota_name = f"dks-bridge-{variant}-ota.bin"
        merged_name = f"dks-bridge-{variant}-merged.bin"
        ota_dst = os.path.join(dist_dir, ota_name)
        merged_dst = os.path.join(dist_dir, merged_name)

        if sign_keys:
            print(f"==> Signing {ota_name} with RSA-3072 via tools/sign-release.sh")
            subprocess.run([sign_script, "--sign", ota_src, ota_dst], check=True)
            subprocess.run([sign_script, "--verify", ota_dst], check=True)
        elif signed_ota_required and not args.allow_unsigned_dev:
            sys.exit(
                f"error: [{variant}] CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y is enabled; "
                "set DKS_OTA_SIGN_KEYS to sign OTA images with tools/sign-release.sh "
                "(or pass --allow-unsigned-dev for local unsigned testing)"
            )
        else:
            if signed_ota_required:
                print(
                    f"warning: [{variant}] packaging unsigned {ota_name} (--allow-unsigned-dev)",
                    file=sys.stderr,
                )
            shutil.copy2(ota_src, ota_dst)

        shutil.copy2(merged_src, merged_dst)

        ota_sha = sha256_file(ota_dst)
        ota_size = os.path.getsize(ota_dst)

        ota_manifest["variants"][variant] = {
            "boardVariant": variant,
            "ota": ota_name,
            "merged": merged_name,
            "size": ota_size,
            "sha256": ota_sha,
            "pqSig": None,
        }

        webtools_manifest = {
            "name": f"DKS RS-232 USB Bridge ({variant})",
            "version": version,
            "builds": [
                {
                    "chipFamily": "ESP32-P4",
                    "parts": [
                        {
                            "path": merged_name,
                            "offset": 0,
                        }
                    ],
                }
            ],
        }
        with open(os.path.join(dist_dir, f"webtools-manifest-{variant}.json"), "w", encoding="utf-8") as f:
            json.dump(webtools_manifest, f, indent=2)
            f.write("\n")

        with open(os.path.join(dist_dir, f"build-flags-{variant}.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(filtered_flags) + "\n")

    with open(os.path.join(dist_dir, "ota-manifest.json"), "w", encoding="utf-8") as f:
        json.dump(ota_manifest, f, indent=2)
        f.write("\n")

    artifact_names = sorted(
        fn for fn in os.listdir(dist_dir)
        if fn != "SHA256SUMS" and os.path.isfile(os.path.join(dist_dir, fn))
    )
    with open(os.path.join(dist_dir, "SHA256SUMS"), "w", encoding="utf-8") as f:
        for fn in artifact_names:
            f.write(f"{sha256_file(os.path.join(dist_dir, fn))}  {fn}\n")

    print(f"Release {version} packaged in {dist_dir}")
    for fn in artifact_names + ["SHA256SUMS"]:
        print(f"  {fn}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
