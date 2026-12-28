"""Deterministic review files. Counts describe reached states, not wall time."""
import csv
import io
from itertools import product

import yaml

from litmus import MODELS


def csv_text(rows):
    buf = io.StringIO()
    writer = csv.DictWriter(buf, fieldnames=list(rows[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
    return buf.getvalue()


def render(suite, table, rows, protocols, metadata):
    tests = suite["tests"]
    outcomes = []
    for name, spec in tests.items():
        for bits in product("01", repeat=len(spec["target"])):
            value = "".join(bits)
            outcomes.append(dict(case=name, bits=value, **{
                m: "allowed" if value in table[name][m]["dtessl"] else "forbidden"
                for m in MODELS}))
    return {
        "matrix.md": markdown(tests, table, rows, len(outcomes) * len(MODELS)),
        "outcomes.csv": csv_text(outcomes),
        "impact.csv": csv_text(rows),
        "evidence.yaml": yaml.safe_dump(
            dict(metadata=metadata, tests=table, protocols=protocols),
            sort_keys=False, width=140, allow_unicode=True),
    }


def totals(rows, group_only=False):
    modes = ["full", "por", "dpor"]
    if group_only:
        modes += ["group", "por+group", "dpor+group"]
    lines = ["| 搜索方式 | 查询数 | 状态 | 边 | DPOR 探测 | 回溯 | 预算等原因回退 |",
             "| --- | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for mode in modes:
        subset = [r for r in rows if r["mode"] == mode]
        counts = [sum(r[k] for r in subset) for k in
                  ("embeddings", "edges", "dpor_probes", "dpor_backtracks", "dpor_fallbacks")]
        lines.append(f"| {mode} | {len(subset)} | " + " | ".join(map(str, counts)) + " |")
    return lines


def markdown(tests, table, rows, observations):
    allowed = sum(len(item["herd7"]) for group in table.values() for item in group.values())
    lines = [
        "# 弱内存验证矩阵", "",
        f"共 {len(tests)} 组测试、{len(tests) * len(MODELS)} 个测试与模型组合，"
        f"逐一核对 {observations} 个寄存器结果。允许 {allowed} 个，禁止 {observations - allowed} 个。"
        "DTESSL 两套编码与 herd7 的结果集合一致。", "",
        "位串按线程编号、线程内读取顺序排列。✓ 表示目标位串允许，× 表示禁止。"
        "数字为该单元所有允许位串的数量。ARM 使用 AArch64。PSO 使用本库的受限 CAT 模型。", "",
        "| 测试 | 目标 | " + " | ".join(MODELS) + " |",
        "| --- | --- |" + " ---: |" * len(MODELS)]
    for case, spec in tests.items():
        target = spec["target"]
        cells = []
        for model in MODELS:
            values = table[case][model]["herd7"]
            cells.append(("✓ " if target in values else "× ") + str(len(values)))
        lines.append(f"| {case} | `{target}` | " + " | ".join(cells) + " |")
    lines += [
        "", "[所有位串](outcomes.csv) · [允许轨迹和循环入口](evidence.yaml) · "
        "[逐查询计数](impact.csv) · [建模范围与复现](../README.md)", "",
        "## 约简影响", "",
        "同一组目标查询按搜索方式求和。找到反例后停止，计数包含探索过的前缀。"
        "探测使用的临时状态未计入状态列。状态数和边数不能直接换算成运行时间。", "",
        "### 所有架构组合，无公平假设", ""]
    focus = [r for r in rows if r["model"] != "protocol" and r["fairness"] == "none" and
             r["claim"] == "Ban" + tests[r["case"]]["target"]]
    lines += totals(focus)
    group = [r for r in focus if tests[r["case"]].get("symmetry")]
    lines += ["", "### 可交换且目标对称的子集，无公平假设", ""] + totals(group, True)
    lines += ["", "### 原始协议示例，无公平假设", ""]
    original = [r for r in rows if r["model"] == "protocol" and r["fairness"] == "none"]
    lines += totals(original)
    lines += ["", "## 公平性影响", "",
              "有限架构实验对所有写者分别施加弱公平和强公平后，所有目标的允许性均保持一致。"
              "下表对照允许无限轮询的协议。组合列对三写者使用 DPOR 和对称群，其余使用 DPOR。", "",
              "| 协议 | 假设 | 结论 | 完整状态 | 组合状态 |", "| --- | --- | --- | ---: | ---: |"]
    for name in dict.fromkeys(r["case"] for r in rows if r["model"] == "protocol" and
                              r["fairness"] == "weak"):
        for policy in ("none", "weak", "strong"):
            by_mode = {r["mode"]: r for r in rows if r["case"] == name and
                       r["model"] == "protocol" and r["fairness"] == policy}
            full = by_mode["full"]
            other = by_mode.get("dpor+group", by_mode["dpor"])
            lines.append(f"| {name} | {policy} | {full['verdict']} | "
                         f"{full['embeddings']} | {other['embeddings']} |")
    return "\n".join(lines) + "\n"
