#!/usr/bin/env python3
"""Black-box correctness tests. No third-party Python packages are required."""

import csv
import math
import pathlib
import subprocess
import sys
import tempfile
import unittest


BINARY = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else pathlib.Path("build/external_pagerank").resolve()
sys.argv = [sys.argv[0]]


def reference_pagerank(edges, damping=0.85, tolerance=1e-13, max_iterations=1000):
    vertices = sorted({vertex for edge in edges for vertex in edge})
    n = len(vertices)
    rank = {vertex: 1.0 / n for vertex in vertices}
    degree = {vertex: 0 for vertex in vertices}
    for source, _ in edges:
        degree[source] += 1
    for _ in range(max_iterations):
        dangling = sum(rank[v] for v in vertices if degree[v] == 0)
        base = (1.0 - damping) / n + damping * dangling / n
        updated = {vertex: base for vertex in vertices}
        for source, destination in edges:
            updated[destination] += damping * rank[source] / degree[source]
        residual = sum(abs(updated[v] - rank[v]) for v in vertices)
        rank = updated
        if residual <= tolerance:
            return rank
    raise AssertionError("Reference implementation did not converge")


def run_program(edges, threads=2, memory_mb=4, header=True, tolerance=1e-11):
    temporary = tempfile.TemporaryDirectory(prefix="external-pagerank-test-")
    root = pathlib.Path(temporary.name)
    input_path = root / "edges.csv"
    with input_path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output)
        if header:
            writer.writerow(["from", "to"])
        writer.writerows(edges)
    result_path = root / "ranks.csv"
    command = [
        str(BINARY),
        "--input", str(input_path),
        "--output", str(result_path),
        "--work-dir", str(root / "work"),
        "--memory-mb", str(memory_mb),
        "--threads", str(threads),
        "--tolerance", str(tolerance),
        "--max-iterations", "300",
        "--header", "auto" if header else "no",
    ]
    process = subprocess.run(command, text=True, capture_output=True, check=False)
    if process.returncode != 0:
        raise AssertionError(f"Program failed ({process.returncode}):\n{process.stdout}\n{process.stderr}")
    with result_path.open(newline="", encoding="utf-8") as source:
        values = {int(row["vertex"]): float(row["rank"]) for row in csv.DictReader(source)}
    return temporary, values, process.stdout


class PageRankTests(unittest.TestCase):
    def assert_matches_reference(self, edges, threads):
        temporary, actual, _ = run_program(edges, threads=threads)
        self.addCleanup(temporary.cleanup)
        expected = reference_pagerank(edges)
        self.assertEqual(set(actual), set(expected))
        for vertex in expected:
            self.assertAlmostEqual(actual[vertex], expected[vertex], delta=2e-10)
        self.assertAlmostEqual(sum(actual.values()), 1.0, delta=2e-10)
        return actual

    def test_sparse_ids_and_dangling_vertex(self):
        edges = [(10, 20), (20, 30), (30, 10), (40, 10), (30, 50)]
        one_thread = self.assert_matches_reference(edges, threads=1)
        four_threads = self.assert_matches_reference(edges, threads=4)
        for vertex in one_thread:
            self.assertAlmostEqual(one_thread[vertex], four_threads[vertex], delta=2e-10)

    def test_negative_ids_duplicates_and_self_loop(self):
        edges = [(-2, 7), (-2, 7), (7, 7), (7, 1000000000), (1000000000, -2)]
        self.assert_matches_reference(edges, threads=3)

    def test_without_header(self):
        edges = [(1, 2), (2, 3), (3, 1)]
        temporary, actual, _ = run_program(edges, header=False)
        self.addCleanup(temporary.cleanup)
        for value in actual.values():
            self.assertAlmostEqual(value, 1.0 / 3.0, delta=1e-12)

    def test_hypernode_forces_multiple_blocks(self):
        # With a 4 MiB budget and four workers this creates several vertex blocks.
        edges = [(0, vertex) for vertex in range(1, 30001)]
        edges.extend((vertex, 0) for vertex in range(1, 30001))
        temporary, actual, stdout = run_program(edges, threads=4, memory_mb=4, tolerance=1e-8)
        self.addCleanup(temporary.cleanup)
        self.assertEqual(len(actual), 30001)
        self.assertAlmostEqual(sum(actual.values()), 1.0, delta=2e-8)
        preparation_line = next(line for line in stdout.splitlines() if line.startswith("Graph prepared:"))
        block_count = int(preparation_line.split(" edges, ")[1].split(" blocks")[0])
        self.assertGreater(block_count, 1)

    def test_malformed_csv_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix="external-pagerank-bad-") as directory:
            root = pathlib.Path(directory)
            (root / "bad.csv").write_text("from,to\n1,not-an-id\n", encoding="utf-8")
            process = subprocess.run(
                [str(BINARY), "--input", str(root / "bad.csv"), "--output", str(root / "out.csv"),
                 "--work-dir", str(root / "work"), "--memory-mb", "4", "--threads", "2"],
                text=True, capture_output=True, check=False,
            )
            self.assertNotEqual(process.returncode, 0)
            self.assertIn("line 2", process.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
