"""Rebuild the suite in a work directory, then compare or deliberately update the snapshot."""
import argparse
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys

import yaml

from litmus import MODELS, model_file
from report import render
from runner import HERE, EXAMPLES, evaluate

SNAPSHOT = HERE / "results"


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def command(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=15, check=True).stdout.strip()


class UniqueLoader(yaml.SafeLoader):
    def construct_mapping(self, node, deep=False):
        result = super().construct_mapping(node, deep=deep)
        if len(node.value) != len(result):
            raise ValueError("duplicate suite key")
        return result


def load_suite():
    spec = yaml.load((HERE / "suite.yaml").read_text(), Loader=UniqueLoader)
    if spec.get("schema") != 1 or not spec["tests"]:
        raise ValueError("missing tests or unsupported suite")
    if set(spec["protocols"]) != {p.stem for p in EXAMPLES.glob("*.dtessl")}:
        raise ValueError("every operational example must be registered in suite.yaml")
    return spec


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--reference", required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--herd", default="herd7")
    parser.add_argument("--jobs", type=int, default=4)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--offline", action="store_true", help="verify against frozen herd7 sets")
    mode.add_argument("--update", action="store_true", help="replace snapshot after live agreement")
    args = parser.parse_args()
    if not 1 <= args.jobs <= 32:
        parser.error("jobs must be in 1..32")
    root = args.work.resolve()
    if root == HERE or root == SNAPSHOT or SNAPSHOT in root.parents:
        parser.error("choose a separate work directory")
    root.mkdir(parents=True, exist_ok=True)
    suite = load_suite()
    metadata = dict(schema=1, dtessl=command(args.cli, "version"),
                    suite_sha256=digest(HERE / "suite.yaml"),
                    protocols={k: digest(EXAMPLES / f"{k}.dtessl") for k in suite["protocols"]})
    baseline = None
    if args.offline:
        saved = yaml.safe_load((SNAPSHOT / "evidence.yaml").read_text())
        baseline = saved["tests"]
        metadata["herd7"] = saved["metadata"]["herd7"]
        metadata["models"] = saved["metadata"]["models"]
        metadata["models"]["PSO"]["sha256"] = digest(HERE / "pso.cat")
    else:
        if not shutil.which(args.herd):
            parser.error("herd7 is required for live validation, or select --offline")
        revision = command(args.herd, "-version").split(",")[0]
        if revision != "7.59":
            parser.error(f"expected herd7 7.59, found {revision}")
        metadata["herd7"] = revision
        metadata["models"] = {
            m: dict(cat=cat, sha256=digest(model_file(args.herd, m)))
            for m, cat in MODELS.items()}
    table, rows, protocols = evaluate(suite, args.cli, args.reference, args.herd, baseline,
                                      root, args.jobs)
    outputs = render(suite, table, rows, protocols, metadata)
    for file, text in outputs.items():
        (root / file).write_text(text, encoding="utf-8")
    if args.update:
        SNAPSHOT.mkdir(exist_ok=True)
        for file in outputs:
            shutil.copyfile(root / file, SNAPSHOT / file)
    else:
        differing = [k for k in outputs if not (SNAPSHOT / k).is_file() or
                     (root / k).read_bytes() != (SNAPSHOT / k).read_bytes()]
        if differing:
            sys.exit(f"snapshot differs in {differing}, review {root}")
    print("reference:", "frozen herd7 outcomes" if args.offline else "live herd7")
    print(f"{len(table)} tests x {len(MODELS)} models, {len(rows)} CLI checks, "
          f"{sum(len(c['dtessl']) for cell in table.values() for c in cell.values())} witnesses")
    print(root / "matrix.md")


if __name__ == "__main__":
    main()
