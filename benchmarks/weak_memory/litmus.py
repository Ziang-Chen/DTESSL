"""Two lowerings for the bounded, single-writer litmus fragment."""
from dataclasses import dataclass
from itertools import product, zip_longest
from functools import lru_cache
from pathlib import Path
import re
import subprocess

MODELS = {"SC": "sc.cat", "TSO": "x86tso.cat", "PSO": "pso.cat",
          "ARM": "aarch64.cat", "RVWMO": "riscv.cat"}


@dataclass(frozen=True)
class Event:
    thread: int
    ordinal: int
    phase: int
    token: str
    read: int

    @property
    def write(self):
        return self.token.startswith("W")

    @property
    def loc(self):
        return self.token[1]

    @property
    def flag(self):
        return self.loc if self.write else f"seen{self.read}"

    @property
    def action(self):
        return f"P{self.thread}I{self.ordinal}_{self.token[:2]}"


def parse(name, spec):
    if not re.fullmatch(r"[A-Za-z][A-Za-z0-9-]*", name):
        raise ValueError(f"invalid test name {name!r}")
    if not isinstance(spec["threads"], list) or not isinstance(spec["target"], str):
        raise ValueError(f"{name}: expected a list of threads and a quoted target")
    events, writes, reads = [], set(), 0
    for t, thread in enumerate(spec["threads"]):
        phase = 0
        tokens = thread.split()
        if not tokens or tokens[0] == "F" or tokens[-1] == "F":
            raise ValueError(f"{name}: missing memory access")
        for i, token in enumerate(tokens):
            if token == "F":
                phase += 1
                continue
            if not re.fullmatch(r"W[xyz](?:\.rel)?|R[xyz](?:\.acq)?", token):
                raise ValueError(f"{name}: unsupported operation {token}")
            event = Event(t, i, phase, token, -1 if token[0] == "W" else reads)
            if event.write:
                if event.loc in writes:
                    raise ValueError(f"{name}: multiple stores to {event.loc}")
                writes.add(event.loc)
            else:
                reads += 1
            events.append(event)
    if (not 1 <= reads <= 4 or not 1 <= len(spec["threads"]) <= 4 or
            any(e.loc not in writes for e in events) or
            not re.fullmatch("[01]" * reads, spec["target"]) or
            not set(spec["allowed"]) <= MODELS.keys()):
        raise ValueError(f"{name}: outside litmus fragment or invalid target")
    # Repeated locations are supported only for the simple forwarding test.
    for i, e in enumerate(events):
        for prev in events[:i]:
            if prev.thread == e.thread and prev.loc == e.loc and not (
                    prev.write and not e.write and len(tokens_for(events, e.thread)) == 2):
                raise ValueError(f"{name}: unsupported same-location sequence")
    return events


def tokens_for(events, t):
    return [e for e in events if e.thread == t]


def bitstrings(events):
    return ["".join(bits) for bits in product("01", repeat=sum(not e.write for e in events))]


def herd_source(name, spec, events, model):
    arch = {"ARM": "AArch64", "RVWMO": "RISCV"}.get(model, "X86")
    arrays, registers = [], []
    locs = sorted({e.loc for e in events})
    initial = [f"{loc}=0;" for loc in locs]
    for t, thread in enumerate(spec["threads"]):
        ops = []
        reg = 0
        if arch != "X86":
            prefix = "X" if arch == "AArch64" else "x"
            initial.extend(f"{t}:{prefix}{i}={loc};" for i, loc in enumerate(locs, 1))
            initial.append(f"{t}:{prefix}5=1;")
        for token in thread.split():
            if token == "F":
                ops.append({"X86": "MFENCE", "AArch64": "DMB SY", "RISCV": "fence rw,rw"}[arch])
                continue
            write, loc = token[0] == "W", token[1]
            addr = locs.index(loc) + 1
            if arch == "AArch64":
                opcode = {"W": "STR", "R": "LDR", "W.rel": "STLR", "R.acq": "LDAR"}[
                    token[0] + token[2:]]
                ops.append(f"{opcode} W{5 if write else 6 + reg},[X{addr}]")
                result = f"X{6 + reg}"
            elif arch == "RISCV":
                if token.endswith(".rel"):
                    ops.append("fence rw,w")
                result = f"x{6 + reg}"
                ops.append(f"sw x5,0(x{addr})" if write else f"lw {result},0(x{addr})")
                if token.endswith(".acq"):
                    ops.append("fence r,rw")
            else:
                result = ("EAX", "EBX", "ECX", "EDX")[reg] if not write else ""
                if model == "PSO" and token.endswith(".rel"):
                    ops.append("SFENCE")
                ops.append(f"MOV [{loc}],$1" if write else f"MOV {result},[{loc}]")
            if not write:
                registers.append(f"{t}:{result}")
                reg += 1
        arrays.append([f"P{t}", *ops])
    rows = [" | ".join(row) + " ;" for row in zip_longest(*arrays, fillvalue="")]
    target = " /\\ ".join(f"{k}={v}" for k, v in zip(registers, spec["target"], strict=True))
    src = [f"{arch} {name}", "{", *initial, "}", *rows,
           "locations [" + "; ".join(registers) + ";]", f"exists ({target})"]
    return "\n".join(src) + "\n", registers


@lru_cache
def model_file(herd, model):
    if model == "PSO":
        return Path(__file__).with_name(MODELS[model]).resolve()
    lib = subprocess.run([herd, "-libdir"], capture_output=True, text=True,
                         timeout=15, check=True).stdout.strip()
    return Path(lib) / MODELS[model]


def run_herd(herd, model, path, registers):
    cat = str(model_file(herd, model))
    proc = subprocess.run([herd, "-model", cat, "-speedcheck", "false", str(path)],
                          capture_output=True, text=True, timeout=60, check=True)
    match = re.search(r"^States (\d+)\s*$", proc.stdout, re.M)
    if not match or proc.stderr or "Observation " not in proc.stdout:
        raise ValueError(f"herd7 failed for {path}: {proc.stderr} {proc.stdout}")
    count = int(match[1])
    outcomes = set()
    for line in proc.stdout[match.end():].strip().splitlines()[:count]:
        values = dict(re.findall(r"(\d+:\w+)=([01]);", line))
        if set(values) != set(registers):
            raise ValueError(f"bad herd7 state {line!r}")
        outcomes.add("".join(values[x] for x in registers))
    if not outcomes or len(outcomes) != count:
        raise ValueError(f"incomplete herd7 enumeration for {path}")
    return sorted(outcomes)


def ordered(a, b, model):
    # Restricted global visibility order. No data, address or control dependencies.
    if a.thread != b.thread:
        return False
    if a.phase != b.phase or a.loc == b.loc or model == "SC":
        return True
    if a.token.endswith(".acq") or b.token.endswith(".rel"):
        return True
    if model == "TSO":
        return not a.write or b.write
    if model == "PSO":
        return not a.write
    return model == "ARM" and a.token.endswith(".rel") and b.token.endswith(".acq")


def dtessl_source(name, events, model):
    lines = [f"// {name} / {model}. One step per visibility event, followed by Finish.",
             "state Memory @ mem initial:"]
    fields = [e.flag for e in events] + [f"r{e.read}" for e in events if not e.write] + ["finished"]
    lines += [f"  {key}: bool = false" for key in fields]

    def step(action, requires, updates):
        lines.extend(["", f"transition {action}():", "  case step (Memory @ mem) -> (Memory @ mem):",
                      "    where:", "      " + " and ".join(requires), "    set @ mem:"])
        lines.extend(f"      {key} = {value}" for key, value in updates.items())

    for i, event in enumerate(events):
        requires = [f"not {event.flag}"] + [a.flag for a in events[:i] if ordered(a, event, model)]
        updates = {event.flag: "true"}
        if not event.write:
            updates[f"r{event.read}"] = f"before.{event.loc}"
        step(event.action, requires, updates)
    step("Finish", ["not finished", *[e.flag for e in events]], {"finished": "true"})
    lines += ["", "procedure Run @ mem:", "  initial (Memory @ mem)"]
    for bits in bitstrings(events):
        values = " and ".join(("" if bit == "1" else "not ") + f"r{i}" for i, bit in enumerate(bits))
        lines += ["", f"Claim Ban{bits} @ procedure Run:", f"  always(not (finished and {values}))"]
    return "\n".join(lines) + "\n"
