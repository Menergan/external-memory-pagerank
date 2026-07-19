#!/usr/bin/env python3
"""Generate a reproducible directed graph with one high-degree vertex"""

import argparse
import csv


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--vertices", type=int, default=100_000)
    parser.add_argument("--extra-edges", type=int, default=500_000)
    parser.add_argument("--output", default="large_edges.csv")
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()
    if args.vertices < 2 or args.extra_edges < 0:
        parser.error("vertices must be >= 2 and extra-edges must be >= 0")

    state = args.seed & 0xFFFFFFFF

    def random_vertex():
        nonlocal state
        state = (1664525 * state + 1013904223) & 0xFFFFFFFF
        return state % args.vertices

    with open(args.output, "w", newline="", encoding="utf-8") as output:
        writer = csv.writer(output)
        writer.writerow(("from", "to"))
        for vertex in range(1, args.vertices):
            writer.writerow((0, vertex))
            writer.writerow((vertex, 0))
        for _ in range(args.extra_edges):
            writer.writerow((random_vertex(), random_vertex()))


if __name__ == "__main__":
    main()
