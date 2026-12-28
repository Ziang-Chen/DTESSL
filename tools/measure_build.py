"""Compare DTESSL Release archive size and build times for two trusted commits."""

import argparse
from pathlib import Path
from statistics import median
import subprocess
import tempfile
import time


ROOT = Path(__file__).resolve().parents[1]
PROBES = ("clean", "evaluator.cpp", "internal_ast.hpp")


def prepare(root, ref):
    commit = subprocess.check_output(
        ["git", "rev-parse", "--verify", "--end-of-options", ref + "^{commit}"],
        cwd=ROOT, text=True,
    ).strip()
    src = root / "source"
    src.mkdir(parents=True)
    archive = subprocess.check_output(["git", "archive", "--format=tar", commit], cwd=ROOT)
    subprocess.run(["tar", "-xf", "-", "-C", src], input=archive, check=True)
    for probe in PROBES[1:]:
        if not (src / "src" / probe).is_file():
            raise FileNotFoundError(f"{ref} has no src/{probe}")
    subprocess.run(
        ["cmake", "-G", "Unix Makefiles", "-S", src, "-B", root / "build",
         "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF", "-DCMAKE_CXX_FLAGS=-Werror"],
        check=True,
    )
    return commit[:12]


def measure(root, jobs):
    build = root / "build"
    command = ["cmake", "--build", build, "--target", "dtessl", "-j", str(jobs)]
    times = []
    counts = []
    source = root / "source" / "src"
    # Older revisions kept DataType and Program::Impl in the same header.
    types = "type_model.hpp" if (source / "type_model.hpp").exists() else "internal_ast.hpp"
    dependencies = []
    for probe in (*PROBES, types):
        if probe != "clean":
            # Some Make versions compare timestamps in whole seconds. Wait
            # outside the timed interval so even the newest object is older.
            time.sleep(1.05)
            (source / probe).touch()
        start = time.monotonic()
        log = subprocess.check_output(command + (["--clean-first"] if probe == "clean" else []))
        times.append(time.monotonic() - start)
        counts.append(log.count(b"Building CXX object"))
        if probe == "clean":
            target = build / "CMakeFiles" / "dtessl.dir"
            dependencies = [p.read_bytes() for p in target.rglob("*.o.d")]
            expected = len(dependencies)
        else:
            marker = f"/src/{probe}".encode()
            expected = sum(marker in deps for deps in dependencies)
        if not counts[-1] or (dependencies and expected != counts[-1]):
            raise RuntimeError(f"{probe} rebuilt {counts[-1]} objects, expected {expected}")
    return (build / "libdtessl.a").stat().st_size, counts, times


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline")
    parser.add_argument("candidate", nargs="?", default="HEAD")
    parser.add_argument("-j", "--jobs", type=int, default=6)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    if min(args.jobs, args.runs) < 1:
        parser.error("jobs and runs must be positive")
    with tempfile.TemporaryDirectory(prefix="dtessl-build-") as tmp:
        paths = [Path(tmp) / name for name in ("base", "test")]
        refs = [prepare(p, ref) for p, ref in zip(paths, (args.baseline, args.candidate))]
        samples = [[], []]
        print(f"Release -j{args.jobs} | bytes | objects | seconds for {', '.join(PROBES)}, DataType header")
        # Discard one warm-up per revision, then alternate the build order.
        for trial in range(args.runs + 1):
            for i in ((1, 0) if trial and trial % 2 == 0 else (0, 1)):
                size, counts, times = measure(paths[i], args.jobs)
                seconds = " ".join(f"{t:.3f}" for t in times)
                print(refs[i], trial or "warmup", size, counts, seconds, flush=True)
                if trial:
                    samples[i].append(times)
        for ref, rows in zip(refs, samples):
            print(ref, "median seconds", *(f"{median(col):.3f}" for col in zip(*rows)))


if __name__ == "__main__":
    main()
