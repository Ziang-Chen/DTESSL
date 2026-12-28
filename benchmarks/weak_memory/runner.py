"""Run DTESSL and herd7 over the same inputs. Never infer a negative from a timeout."""
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from hashlib import sha256
import json
import re
from pathlib import Path
import subprocess

from litmus import MODELS, bitstrings, dtessl_source, herd_source, ordered, parse, run_herd

HERE = Path(__file__).resolve().parent
EXAMPLES = HERE.parents[1] / "examples" / "weak_memory"
COUNTERS = ("embeddings", "edges", "por_pruned_edges", "dpor_pruned_edges",
            "symmetry_pruned_edges", "dpor_probes", "dpor_backtracks", "dpor_fallbacks")


@dataclass
class Query:
    case: str
    model: str
    file: Path
    claim: str
    mode: str
    fairness: str
    options: list
    expected: bool | None
    events: list | None = None


def modes(symmetry):
    for suffix, args in [("", []), ("+group", [f"--symmetry-group={symmetry}"])]:
        if suffix and not symmetry:
            continue
        yield ("group" if suffix else "full"), args
        yield "por" + suffix, ["--por", *args]
        yield "dpor" + suffix, ["--dpor", *args]


def check_trace(events, model, schedule, bits):
    """Decode a complete visibility order independently of the reported verdict."""
    by_name = {e.action: e for e in events}
    if (len(schedule) != len(events) + 1 or schedule[-1] != "Finish"
            or set(schedule[:-1]) != by_name.keys()):
        raise ValueError("not a complete visibility schedule")
    memory, seen, result = set(), set(), ["?"] * len(bits)
    for name in schedule[:-1]:
        e = by_name[name]
        for a in events[:events.index(e)]:
            if ordered(a, e, model) and a not in seen:
                raise ValueError(f"missing predecessor for {name}")
        if e.write:
            memory.add(e.loc)
        else:
            result[e.read] = "1" if e.loc in memory else "0"
        seen.add(e)
    if "".join(result) != bits:
        raise ValueError(f"witness read {result}, expected {bits}")


def solve(cli, q):
    args = [cli, "verify-claim", str(q.file), q.claim, "--require-verified", "--json", *q.options]
    process = subprocess.run(args, capture_output=True, text=True, timeout=90)
    if process.returncode not in (0, 3) or process.stderr:
        raise RuntimeError(f"{args}: exit {process.returncode} {process.stderr} {process.stdout[:600]}")
    result = json.loads(process.stdout)
    violation = process.returncode == 3
    expected_status = "counterexample" if violation else "verified"
    scope, coverage = result["scope"], result["coverage"]
    if (result["status"] != expected_status or result["claim"] != q.claim or
            result["source_sha256"] != sha256(q.file.read_bytes()).hexdigest() or
            coverage["truncated"] or not coverage["candidate_enumeration_complete"] or
            not coverage["input_domain_complete"] or scope["profile"] != "single-transition" or
            scope["por"] != ("--por" in q.options) or scope["dpor"] != ("--dpor" in q.options) or
            scope["symmetry_group"] != [row for arg in q.options if arg.startswith("--symmetry-group=")
                                        for row in arg.split("=")[1].split(":")]):
        raise ValueError(f"incomplete or mismatched result for {args}")
    for strength in ("weak", "strong"):
        if scope[strength + "_fair"] != [arg.split("=")[1] for arg in q.options
                                         if arg.startswith(f"--{strength}-fair=")]:
            raise ValueError(f"lost fairness assumption: {args}")
    if q.expected is not None and violation != q.expected:
        raise ValueError(f"protocol mismatch for {args}: {result['status']}")
    witness = result["witness"]
    trace = None
    if violation:
        if (not witness["replay_verified"] or not witness["property_violation_verified"]
                or witness["property"] != q.claim):
            raise ValueError(f"unvalidated witness for {args}")
        frames = witness["frames"][1:]
        schedule = [f["inputs"][0]["symbol"] for f in frames]
        if q.events:
            if witness["kind"] != "finite":
                raise ValueError("unexpected non-finite litmus trace")
            check_trace(q.events, q.model, schedule, q.claim[3:])
        trace = {"kind": witness["kind"], "steps": " ".join(schedule)}
        if witness["loop_start"] is not None:
            trace["loop_start"] = witness["loop_start"]
    elif witness is not None:
        raise ValueError("verified query has a witness")
    metrics = {k: result["explored"][k] for k in COUNTERS}
    return (dict(case=q.case, model=q.model, claim=q.claim, mode=q.mode, fairness=q.fairness,
                 verdict=result["status"], **metrics), trace)


def replay_named(cli, program, traces):
    """Emit standalone named traces, re-inject them through the runtime and decode final registers."""
    replay = program.with_suffix(".replay.dtessl")
    lines = [program.read_text()]
    for value, path in traces.items():
        lines.extend([f"trace Witness{value}:", "  replay:"])
        lines.extend(f"    inject {a}() @ Run -> {a}.step" for a in path.split())
        lines.extend(["  capture closed:", "    procedure (Run)", ""])
    replay.write_text("\n".join(lines))
    for value, path in traces.items():
        proc = subprocess.run([cli, "trace", str(replay), "Witness" + value], timeout=60,
                              capture_output=True, text=True, check=True)
        output = proc.stdout
        expected = f"trace Witness{value} closed rounds={len(path.split())} replayable=yes"
        final = output.rsplit("state {Memory@mem} -> {Memory@mem} {", 1)
        if proc.stderr or not output.startswith(expected) or len(final) != 2:
            raise ValueError(f"{replay}: incomplete runtime replay")
        fields = dict(re.findall(r"^  (\w+) = (true|false)$", final[1], re.M))
        actual = "".join("1" if fields[f"r{i}"] == "true" else "0" for i in range(len(value)))
        if actual != value or fields["finished"] != "true":
            raise ValueError(f"{replay}: named replay expected {value}, got {actual}")


def cell(cli, checker, herd, baseline, root, name, spec, model):
    events = parse(name, spec)
    folder = root / model / name
    folder.mkdir(exist_ok=True, parents=True)
    litmus = folder / f"{name}.litmus"
    program = folder / f"{name}.dtessl"
    text, registers = herd_source(name, spec, events, model)
    litmus.write_text(text)
    program.write_text(dtessl_source(name, events, model))
    digest = sha256(litmus.read_bytes()).hexdigest()
    if baseline is None:
        reference = run_herd(herd, model, litmus, registers)
    else:
        saved = baseline[name][model]
        if digest != saved["litmus_sha256"]:
            raise ValueError(f"{name}/{model}: changed input needs a live herd7 run")
        reference = saved["herd7"]
    bits, traces, rows = bitstrings(events), {}, []
    target = spec["target"]
    for value in bits:
        # A non-invariant outcome may distinguish two otherwise identical
        # threads. Only request group reduction for the declared target.
        symmetry = spec.get("symmetry") if value == target else None
        for mode, options in modes(symmetry):
            row, trace = solve(cli, Query(name, model, program, "Ban" + value, mode, "none",
                                          options, None, events))
            if mode == "full" and trace:
                traces[value] = trace["steps"]
            if bool(trace) != (value in traces):
                raise ValueError(f"{name}/{model}/{value} changed under {mode}")
            rows.append(row)
    claims = ["Ban" + value for value in bits]
    independent = subprocess.run([checker, str(program), *claims], capture_output=True,
                                 text=True, check=True, timeout=120)
    expected = ["Ban" + val + (" counterexample" if val in traces else " verified")
                for val in bits]
    if independent.stderr or independent.stdout.splitlines() != expected:
        raise ValueError(f"{name}/{model} reference encoding diverged: {independent.stdout}")
    if sorted(traces) != reference:
        raise ValueError(f"{name}/{model} DTESSL={sorted(traces)}, herd7={reference}")
    if (target in traces) != (model in spec["allowed"]):
        raise ValueError(f"{name}/{model} distinguished outcome changed")
    replay_named(cli, program, traces)
    # Fairness names the store families and is symmetric in the writer pair.
    # A finite completed litmus must have the same outcomes under either policy.
    for fair in ("weak", "strong"):
        policy = [f"--{fair}-fair={e.action}" for e in events if e.write]
        for mode, options in modes(spec.get("symmetry")):
            row, _ = solve(cli, Query(name, model, program, "Ban" + target, mode, fair,
                                      options + policy, target in traces, events))
            rows.append(row)
    return name, model, dict(litmus_sha256=digest,
                                  source_sha256=sha256(program.read_bytes()).hexdigest(),
                                  herd7=reference, dtessl=traces), rows


def protocol(cli, name, spec):
    rows, traces = [], {}
    path = EXAMPLES / f"{name}.dtessl"
    policies = ("none", "weak", "strong") if "fair" in spec else ("none",)
    for i, fair in enumerate(policies):
        expected = spec["violation"][i] if len(policies) == 3 else spec["violation"]
        policy = [] if i == 0 else [f"--{fair}-fair={a}" for a in spec["fair"]]
        for mode, options in modes(spec.get("symmetry")):
            row, trace = solve(cli, Query(name, "protocol", path, spec["claim"], mode, fair,
                                          options + policy, expected))
            if mode == "full" and trace:
                traces[fair] = trace
            rows.append(row)
    return rows, traces


def evaluate(suite, cli, checker, herd, baseline, root, jobs):
    table = {name: {} for name in suite["tests"]}
    rows, schedules = [], {}
    with ThreadPoolExecutor(max_workers=jobs) as executor:
        pending = [executor.submit(cell, cli, checker, herd, baseline, root, name, spec, model)
                   for name, spec in suite["tests"].items() for model in MODELS]
        for future in pending:
            name, model, record, measurements = future.result()
            table[name][model] = record
            rows.extend(measurements)
    for name, spec in suite["protocols"].items():
        measurements, traces = protocol(cli, name, spec)
        rows.extend(measurements)
        if traces:
            schedules[name] = traces
    return table, rows, schedules
