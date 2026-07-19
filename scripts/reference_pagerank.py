#!/usr/bin/env python3
"""Small in-memory reference used only to validate, never to process large graphs"""

import argparse
import csv


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("input")
    parser.add_argument("--damping", type=float, default=0.85)
    parser.add_argument("--tolerance", type=float, default=1e-12)
    args = parser.parse_args()
    with open(args.input, newline="", encoding="utf-8") as source:
        edges = [(int(row["from"]), int(row["to"])) for row in csv.DictReader(source)]
    vertices = sorted({v for edge in edges for v in edge})
    degree = {v: 0 for v in vertices}
    for source, _ in edges:
        degree[source] += 1
    rank = {v: 1.0 / len(vertices) for v in vertices}
    for iteration in range(1, 1001):
        dangling = sum(rank[v] for v in vertices if degree[v] == 0)
        base = (1 - args.damping) / len(vertices) + args.damping * dangling / len(vertices)
        updated = {v: base for v in vertices}
        for source, destination in edges:
            updated[destination] += args.damping * rank[source] / degree[source]
        residual = sum(abs(updated[v] - rank[v]) for v in vertices)
        rank = updated
        if residual <= args.tolerance:
            break
    print(f"iterations={iteration}, residual={residual:.12g}, rank_sum={sum(rank.values()):.12g}")
    for vertex in vertices[:20]:
        print(f"{vertex},{rank[vertex]:.17g}")


if __name__ == "__main__":
    main()
