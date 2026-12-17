#!/bin/bash
# Run from a Windows Git Bash shell with LLVM-MinGW and Python on PATH.
set -euo pipefail
cd "$(dirname "$0")/.."
git rev-parse HEAD
clang++ --version
python --version
bash build.sh Release
SANITIZE=0 bash tests/run_tests.sh
SANITIZE=1 bash tests/run_tests.sh
clang++ -std=c++20 -O2 -Isrc tests/test_corpses.cpp -o build/membership.exe
for run in 1 2 3; do ./build/membership.exe --benchmark; done

# Make a copy per case so that quoted includes inside the production sources also see the changed header.
python - <<'PY'
from pathlib import Path
import shutil
import subprocess
import tempfile

cases = [
    ("script_shape", "verified && active && enabled", "verified && enabled", "core"),
    ("script_shape", "b[i + 9] != local", "b[i + 9] == 0xff", "core"),
    ("script_shape", "std::search(known.graph, limit, b + i + 1, b + i + 9) != limit", "false", "core"),
    ("perf_core", "std::ptrdiff_t(n / 100)", "std::ptrdiff_t(0)", "core"),
    ("cpu_window", "request.id == last.id + 1", "request.id > last.id", "cpu_window"),
    ("armor_policy", "paint != ArmorQuery::Unknown", "true", "armor"),
    ("armor_policy", "lastScan + 4", "lastScan + 3", "armor"),
    ("corpse_membership", "count < kIndexThreshold", "count <= kIndexThreshold", "corpses"),
    ("render_scan", "kMaxSkipPasses = 7", "kMaxSkipPasses = 14", "render"),
    ("owned_outputs", "if (owner_) owner_->Release();", "", "outputs"),
    ("scheduling", "&& !blendOptIn", "&& false", "bench"),
    ("scheduling", "enabled ? value : original;", "enabled ? value : 50;", "scheduling"),
    ("armor_policy", "if (shadowOff && shadow())", "if (shadowOff)", "armor"),
    ("render_scan", "now - classified < 32", "true", "render"),
]

for i, (name, old, new, test) in enumerate(cases, 1):
    with tempfile.TemporaryDirectory(dir="build") as work:
        root = Path(work)
        shutil.copytree("src", root / "src")
        (root / "tests").mkdir()
        src = Path(f"tests/test_{test}.cpp")
        shutil.copyfile(src, root / src)
        header = root / "src/core" / (name + ".h")
        text = header.read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit(f"case {i} needs an updated source match in {name}")
        header.write_text(text.replace(old, new), encoding="utf-8")
        exe = root / "test.exe"
        subprocess.run(["clang++", "-std=c++20", "-O0", "-I" + str(root / "src"),
                        str(root / src), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, timeout=30)
        output = (result.stdout + result.stderr).decode(errors="replace")
        if not result.returncode or not any(token in output for token in ("FAIL ", "Assertion failed", "expected 0 ms")):
            raise SystemExit(f"case {i} did not reach a failing check in {src}\n{output}")
        print(f"{i}/{len(cases)} {name} detected by {src.name}", flush=True)
PY
sha256sum build/winhttp.dll
