#!/usr/bin/env python3
"""Build patched VoodooI2CHID.kext on macOS (GitHub Actions or local Xcode CLT)."""

import os
import plistlib
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WS = Path(os.environ.get("HID_WORKSPACE", os.environ.get("GITHUB_WORKSPACE", HERE.parent.parent)))
SDK = Path(os.environ.get("MACKERNELSDK", WS / "MacKernelSDK"))
OUT = HERE / "dist"
IDENT = "com.alexandred.VoodooI2CHID"
VER = "1.0.0"


def run(cmd):
    print("+", " ".join(str(x) for x in cmd), flush=True)
    try:
        subprocess.run([str(x) for x in cmd], check=True)
    except subprocess.CalledProcessError as e:
        print(f"!!! command failed rc={e.returncode}: {' '.join(str(x) for x in cmd)}", flush=True)
        raise SystemExit(e.returncode)


def main():
    if not (SDK / "Headers").is_dir() or not (SDK / "Library/x86_64/libkmod.a").is_file():
        sys.exit(f"MacKernelSDK not found at {SDK}")
    if OUT.exists():
        shutil.rmtree(OUT)
    objdir = OUT / "obj"
    objdir.mkdir(parents=True, exist_ok=True)

    kext_flags = [
        "xcrun", "clang++", "-arch", "x86_64", "-std=c++17", "-O2", "-g",
        "-fapple-kext", "-fno-exceptions", "-fno-rtti",
        "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-mno-red-zone", "-fstack-usage", "-nostdinc",
        "-DKERNEL", "-DKERNEL_PRIVATE", "-DDRIVER_PRIVATE",
        "-D__APPLE__", "-D__MACH__", "-DAPPLE", "-DNeXT",
        "-DAPPLE_KEXT_ASSERTIONS=1", "-fno-common",
        "-mmacosx-version-min=10.11",
        "-I" + str(SDK / "Headers"),
        "-I" + str(HERE),
        "-I" + str(HERE / "VoodooI2CHID"),
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-deprecated-declarations",
        "-Wno-unused-variable", "-Wno-unused-function", "-Wno-sign-compare",
        "-Wno-missing-field-initializers", "-Wno-reorder-ctor",
        "-w",
        "-fdebug-compilation-dir=.",
    ]
    c_flags = ["xcrun", "clang", "-std=c11"] + [
        x for x in kext_flags[2:]
        if x not in ("-std=c++17", "-fapple-kext", "-fno-rtti", "-fno-exceptions")
    ]

    bundle = OUT / "VoodooI2CHID.kext" / "Contents"
    (bundle / "MacOS").mkdir(parents=True, exist_ok=True)

    info_c = objdir / "VoodooI2CHID_kmod_info.c"
    info_c.write_text(
        "#include <mach/kmod.h>\n"
        "extern kern_return_t _start(kmod_info_t *, void *);\n"
        "extern kern_return_t _stop(kmod_info_t *, void *);\n"
        "extern kern_return_t VoodooI2CHID_start(kmod_info_t *, void *);\n"
        "extern kern_return_t VoodooI2CHID_stop(kmod_info_t *, void *);\n"
        f'__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL({IDENT}, "{VER}", _start, _stop)\n'
        "__private_extern__ kmod_start_func_t *_realmain = VoodooI2CHID_start;\n"
        "__private_extern__ kmod_stop_func_t *_antimain = VoodooI2CHID_stop;\n"
        "__private_extern__ int _kext_apple_cc = __APPLE_CC__;\n"
    )

    sources = sorted((HERE / "VoodooI2CHID").rglob("*.cpp"))
    objs = []
    for src in sources:
        obj = objdir / (src.relative_to(HERE / "VoodooI2CHID").as_posix().replace("/", "_") + ".o")
        run(kext_flags + ["-c", src, "-o", obj])
        objs.append(obj)
    obj_info = objdir / "VoodooI2CHID_kmod_info.o"
    run(c_flags + ["-c", info_c, "-o", obj_info])
    objs.append(obj_info)

    exe = bundle / "MacOS/VoodooI2CHID"
    run([
        "xcrun", "ld", "-arch", "x86_64", "-kext", "-undefined", "dynamic_lookup",
        "-no_fixup_chains", "-macos_version_min", "10.11", "-o", exe,
        *objs, SDK / "Library/x86_64/libkmod.a",
    ])
    run(["xcrun", "dsymutil", exe, "-o", OUT / "VoodooI2CHID.kext.dSYM"])
    run(["xcrun", "strip", "-S", exe])

    plist = plistlib.loads((HERE / "VoodooI2CHID/Info.plist").read_bytes())
    def subst(v):
        if isinstance(v, str):
            return (v.replace("$(EXECUTABLE_NAME)", "VoodooI2CHID")
                     .replace("$(PRODUCT_BUNDLE_IDENTIFIER)", IDENT)
                     .replace("$(PRODUCT_NAME)", "VoodooI2CHID"))
        if isinstance(v, dict):
            return {subst(k): subst(x) for k, x in v.items()}
        if isinstance(v, list):
            return [subst(x) for x in v]
        return v
    plist = subst(plist)
    plist["CFBundleVersion"] = VER
    plist["CFBundleShortVersionString"] = VER
    plist["OSBundleCompatibleVersion"] = VER
    (bundle / "Info.plist").write_bytes(plistlib.dumps(plist))

    print("Build OK:", OUT)


if __name__ == "__main__":
    main()
