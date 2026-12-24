#!/usr/bin/env python3
"""Write a host-usable compile_commands.json for the bridge firmware (clangd / clang-tidy).

An ESP-IDF build in the Docker image records container paths (/project/..., /opt/esp/...).
This script remaps container project paths to the host checkout and strips GCC-only flags
that Clang-based tooling rejects.

usage: firmware-compdb.py <build-dir-on-host> <project-dir-on-host> [--main-dir NAME] [--out FILE]
  <build-dir-on-host>   the directory that holds compile_commands.json from `idf.py -B build ...`
  <project-dir-on-host> what was mounted at /project for that build
  --main-dir NAME       name of the main component directory in the real source tree when the build
                        used `main` and the source tree uses another name (for example `src`)
  --source-dir DIR      real source tree, when it is not <project-dir-on-host>
  --out FILE            default: <project-dir-on-host>/compile_commands.json
  --resource-dir DIR    optional clang builtin headers dir (stddef.h, stdbool.h, ...)
Only the firmware's own translation units are kept; ESP-IDF's are found through headers.
"""
import argparse
import json
import os
import re
import shlex
import sys

DROP = re.compile(
    r"^(-m.*|-fno-malloc-dce|-fzero-init-padding-bits=.*|-fno-shrink-wrap|-fstrict-volatile-bitfields"
    r"|-fno-tree-switch-conversion|-fno-jump-tables|-fmacro-prefix-map=.*|-fdiagnostics-color=.*"
    r"|-fno-reorder-functions|-fanalyzer|-Wno-error=.*|-Werror.*)$"
)

ap = argparse.ArgumentParser()
ap.add_argument("build_dir")
ap.add_argument("project_dir")
ap.add_argument("--main-dir", default="main")
ap.add_argument("--source-dir")
ap.add_argument("--out")
ap.add_argument("--resource-dir", default="")
a = ap.parse_args()

build = os.path.abspath(a.build_dir)
proj = os.path.abspath(a.project_dir)
src = os.path.abspath(a.source_dir or proj)
main_real = os.path.join(src, a.main_dir)
out_path = os.path.abspath(a.out) if a.out else os.path.join(proj, "compile_commands.json")


def remap(s: str) -> str:
    s = s.replace("/project/main", main_real)
    if not build.startswith(os.path.join(proj, "build") + os.sep):
        s = s.replace("/project/build", build)
    return s.replace("/project", proj)


with open(os.path.join(build, "compile_commands.json"), encoding="utf-8") as fh:
    db = json.load(fh)

out = []
for e in db:
    if not (e["file"].startswith("/project/main/") or e["file"].startswith("/project/components/dks_core/")):
        continue
    args = []
    for x in e.get("arguments") or shlex.split(e["command"]):
        if x.startswith("@"):  # response file written by the ESP-IDF build; holds container paths too
            with open(remap(x[1:]), encoding="utf-8") as rf:
                args += shlex.split(rf.read())
        else:
            args.append(x)
    f = remap(e["file"])
    keep, skip = [], False
    use_picolibc = False
    for x in args:
        if skip:
            skip = False
            continue
        if x in ("-o", "-MF", "-MT"):
            skip = True
            continue
        if x.startswith(("-specs=", "--specs=")):
            if "picolibc" in x:
                use_picolibc = True
            continue
        if x in ("-MD", "-MMD", "-c") or DROP.match(x):
            continue
        rx = remap(x)
        if rx == f:
            continue
        keep.append(rx)
    extra = []
    if use_picolibc and keep:
        pico_inc = os.path.join(os.path.dirname(os.path.dirname(keep[0])), "picolibc", "include")
        if os.path.isdir(pico_inc):
            extra += ["-isystem", pico_inc]
    if a.resource_dir and os.path.isdir(a.resource_dir):
        extra.append(f"-resource-dir={a.resource_dir}")
    out.append({"directory": build, "file": f, "arguments": keep + extra + ["-c", f]})

missing = [o["file"] for o in out if not os.path.exists(o["file"])]
with open(out_path, "w", encoding="utf-8") as fh:
    json.dump(out, fh, indent=1)
print(f"{len(out)} entries -> {out_path}; files missing on host: {len(missing)}")
for m in missing:
    print("  missing", m)
sys.exit(1 if missing or not out else 0)
