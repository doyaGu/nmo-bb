#!/usr/bin/env python3
"""Check that a project that adds nmo-bb as a subdirectory keeps its own libivp options.

CMake arguments after "--" go to the configure steps, such as
-DNMO_ENGINE_SOURCE=; only configures, against a stand-in for libivp.
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OPTIONS = ("IVP_BUILD_TESTS", "IVP_BUILD_BENCHMARKS")


def write_fake_ivp(work_dir: Path) -> Path:
    fake_ivp = work_dir / "fake-libivp"
    (fake_ivp / "include" / "ivp" / "dynamics").mkdir(parents=True, exist_ok=True)
    (fake_ivp / "include" / "ivp" / "dynamics" / "ivp_phantom.h").write_text(
        """#ifndef FAKE_IVP_PHANTOM_H
#define FAKE_IVP_PHANTOM_H
struct ivp_object;
void ivp_object_rollback_phantom_conversion(struct ivp_object *obj);
#endif
""",
        encoding="utf-8",
    )
    (fake_ivp / "ivp_dummy.c").write_text("int ivp_dummy_symbol(void) { return 0; }\n", encoding="utf-8")
    (fake_ivp / "CMakeLists.txt").write_text(
        """cmake_minimum_required(VERSION 3.15...3.31)
project(fake_ivp LANGUAGES C)
option(IVP_BUILD_TESTS "Fake IVP tests" OFF)
option(IVP_BUILD_BENCHMARKS "Fake IVP benchmarks" OFF)
file(WRITE "${CMAKE_BINARY_DIR}/ivp_observed.txt"
     "IVP_BUILD_TESTS=${IVP_BUILD_TESTS}\\nIVP_BUILD_BENCHMARKS=${IVP_BUILD_BENCHMARKS}\\n")
add_library(ivp STATIC ivp_dummy.c)
""",
        encoding="utf-8",
    )
    return fake_ivp


def check_parent(work_dir: Path, fake_ivp: Path, generator: str, cmake_args: list[str],
                 preset: bool) -> bool:
    name = "parent_override_on" if preset else "parent_default_off"
    expected = "ON" if preset else "OFF"
    source, build = work_dir / f"{name}-src", work_dir / f"{name}-bld"
    source.mkdir(parents=True, exist_ok=True)
    overrides = "".join(f'set({option} ON CACHE BOOL "Parent override")\n' for option in OPTIONS) if preset else ""
    (source / "CMakeLists.txt").write_text(
        f"""cmake_minimum_required(VERSION 3.15...3.31)
project({name} LANGUAGES C)
{overrides}set(NMO_IVP_SOURCE_DIR "{fake_ivp.as_posix()}" CACHE PATH "")
set(NMO_BUILD_TESTS OFF CACHE BOOL "")
set(NMO_RENDER OFF CACHE BOOL "")
set(NMO_VIEWER OFF CACHE BOOL "")
add_subdirectory("{ROOT.as_posix()}" packs)
""",
        encoding="utf-8",
    )
    subprocess.run(["cmake", "-S", str(source), "-B", str(build), "-G", generator,
                    "-DCMAKE_BUILD_TYPE=Release", *cmake_args], check=True)
    observed = (build / "ivp_observed.txt").read_text(encoding="utf-8").split()
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    ok = observed == [f"{option}={expected}" for option in OPTIONS] and all(
        f"{option}:BOOL={expected}" in cache for option in OPTIONS)
    print(f"{name}: {'ok' if ok else f'expected {expected}, libivp saw {observed}'}")
    return ok


def main(argv: list[str]) -> int:
    split = argv.index("--") if "--" in argv else len(argv)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--generator", default="Ninja")
    args = parser.parse_args(argv[:split])
    work_dir = args.work_dir.resolve()
    if work_dir.exists() and any(work_dir.iterdir()):
        print(f"error: {work_dir} is not empty", file=sys.stderr)
        return 1
    work_dir.mkdir(parents=True, exist_ok=True)
    fake_ivp = write_fake_ivp(work_dir)
    results = [check_parent(work_dir, fake_ivp, args.generator, argv[split + 1:], preset)
               for preset in (True, False)]
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
