#!/usr/bin/env python3
# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Compares clang-warp with clang -O0 on random C programs: fuzz.py <clang-warp> <seconds> [first seed]

Needs csmith and its headers (Ubuntu: csmith libcsmith-dev). Keeps the directory of each program that fails.
"""
import collections
import os
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

if len(sys.argv) < 3:
    sys.exit(__doc__)
warp = os.path.abspath(sys.argv[1])
end = time.time() + float(sys.argv[2])
first = int(sys.argv[3]) if len(sys.argv) > 3 else 1000
clang = os.environ.get("CLANG", "clang-18")
include = os.environ.get("CSMITH_INCLUDE", "/usr/include/csmith")
root = tempfile.mkdtemp(prefix="warp-fuzz-")
modes = {
    "turbo": "--warp-pipeline=turbo -O3",
    "turbo-haswell": "--warp-pipeline=turbo -O3 -march=haswell",
    "turbo-stream": "--warp-pipeline=turbo --warp-stream --warp-partition=1500 -O2",
    "default": "--warp-partition=1500 -O3",
}


def run(command, directory, limit):
    try:
        p = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=limit)
        return p.returncode, p.stdout
    except subprocess.TimeoutExpired:
        return "timeout", ""


def test(seed):
    if time.time() > end:
        return None
    d = os.path.join(root, str(seed))
    os.mkdir(d)
    make = ["csmith", "--seed", str(seed), "-o", "a.c"] + (["--float"] if seed % 3 == 0 else [])
    build = lambda compiler, flags, out: run([compiler, *flags.split(), "-w", "-I" + include, "a.c", "-o", out], d, 90)
    if run(make, d, 20)[0] or build(clang, "-O0", "ref")[0]:
        result = "not generated"
    else:
        want = run(["./ref"], d, 5)
        if want[0]:
            result = "does not end"
        elif build(clang, "-O3", "o3")[0] or run(["./o3"], d, 5) != want:
            result = "clang -O3 differs"
        else:
            bad = [m for m, f in modes.items() if build(warp, f, m)[0] or run(["./" + m], d, 5) != want]
            if bad:
                print("FAIL seed", seed, *bad, d, flush=True)
                return "FAIL"
            result = "ok"
    shutil.rmtree(d)
    return result


with ThreadPoolExecutor(os.cpu_count()) as pool:
    results = collections.Counter(r for r in pool.map(test, range(first, first + 100000)) if r)
print(dict(results))
sys.exit(1 if results["FAIL"] else 0)
