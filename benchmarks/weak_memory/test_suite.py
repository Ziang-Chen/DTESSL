import json
from pathlib import Path
from subprocess import CompletedProcess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import yaml

from litmus import MODELS, bitstrings, herd_source, ordered, parse, run_herd
from run import UniqueLoader, digest, load_suite
from runner import HERE, Query, check_trace, solve


class Tests(unittest.TestCase):
    def setUp(self):
        self.suite = load_suite()
        self.sb = self.suite["tests"]["SB"]
        self.events = parse("SB", self.sb)

    def test_duplicate_key(self):
        with self.assertRaisesRegex(ValueError, "duplicate"):
            yaml.load("tests: {SB: {}, SB: {}}", Loader=UniqueLoader)

    def test_reject_outside_fragment(self):
        for threads in (["Wx", "Wx Ry"], ["Rx", "Wy"], ["Wx Rx Rx"], ["Wx Ry", "Wy Rx.bad"]):
            with self.subTest(threads=threads), self.assertRaises(ValueError):
                parse("SB", dict(self.sb, threads=threads))

    def test_isa_mapping(self):
        spec = self.suite["tests"]["SB-RA"]
        events = parse("SB-RA", spec)
        arm, _ = herd_source("SB-RA", spec, events, "ARM")
        rv, _ = herd_source("SB-RA", spec, events, "RVWMO")
        self.assertIn("STLR W5", arm)
        self.assertIn("LDAR W6", arm)
        self.assertIn("fence rw,w", rv)
        self.assertIn("fence r,rw", rv)
        self.assertTrue(ordered(events[0], events[1], "ARM"))
        self.assertFalse(ordered(events[0], events[1], "RVWMO"))

    def test_pso(self):
        spec = self.suite["tests"]["MP"]
        a, b, c, d = parse("MP", spec)
        self.assertTrue(ordered(a, b, "TSO"))
        self.assertFalse(ordered(a, b, "PSO"))
        self.assertTrue(ordered(c, d, "PSO"))
        self.assertFalse(ordered(c, d, "ARM"))

    def test_trace_must_be_complete_ordered_and_match(self):
        path = "P0I1_Ry P1I0_Wy P1I1_Rx P0I0_Wx Finish".split()
        check_trace(self.events, "TSO", path, "00")
        for model, steps, value in (("SC", path, "00"), ("TSO", path, "10"),
                                    ("TSO", path[:-1], "00"), ("TSO", path[1:], "00")):
            with self.assertRaises(ValueError):
                check_trace(self.events, model, steps, value)

    def test_refuse_malformed_or_empty_herd_results(self):
        for text in ("", "States 0\nObservation SB Never 0 0",
                     "States 1\n0:EAX=1;\nObservation SB Never 0 0"):
            with patch("litmus.subprocess.run", return_value=CompletedProcess([], 0, text, "")):
                with self.assertRaises(ValueError):
                    run_herd("herd7", "PSO", Path("test.litmus"), ["0:EAX", "1:EAX"])

    def test_cutoff_never_means_forbidden(self):
        with TemporaryDirectory() as temp:
            path = Path(temp) / "case"
            path.write_text("test")
            q = Query("SB", "SC", path, "Ban00", "full", "none", [], None)
            result = {"claim": q.claim, "source_sha256": digest(path), "status": "verified",
                      "coverage": {"truncated": True}, "scope": {}}
            with patch("runner.subprocess.run",
                       return_value=CompletedProcess([], 0, json.dumps(result), "")):
                with self.assertRaisesRegex(ValueError, "incomplete"):
                    solve("dtessl", q)

    def test_snapshot_coverage(self):
        data = yaml.safe_load((HERE / "results/evidence.yaml").read_text())
        self.assertEqual(data["metadata"]["suite_sha256"], digest(HERE / "suite.yaml"))
        self.assertEqual(set(data["tests"]), set(self.suite["tests"]))
        for name, variants in data["tests"].items():
            self.assertEqual(set(variants), set(MODELS))
            spec = self.suite["tests"][name]
            events = parse(name, spec)
            for model, cell in variants.items():
                self.assertEqual(cell["herd7"], sorted(cell["dtessl"]))
                self.assertEqual(spec["target"] in cell["herd7"], model in spec["allowed"])
                self.assertLessEqual(set(cell["herd7"]), set(bitstrings(events)))
                for value, steps in cell["dtessl"].items():
                    check_trace(events, model, steps.split(), value)


if __name__ == "__main__":
    unittest.main()
