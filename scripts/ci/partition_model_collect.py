#!/usr/bin/env python3
"""Plan signature collection and combine the available partition fixtures."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from onnx_signature import SCHEMA, dump, read_assets


# WP3.1 measured 19.018 minutes for 2,668,572,667 archive bytes.
MINUTES_PER_BYTE = 19.018 / 2_668_572_667
TARGET_MINUTES = 200
LOCK_BYTES = 300_000_000  # Matches the signature lock in collect_one_sherpa_release_stream.sh.


def partition_minutes(costs, count):
    totals = [0.0] * count
    for index, cost in enumerate(costs):
        totals[index % count] += cost
    return totals


def release_sizes(snapshot, limit):
    sizes = [int(line.rsplit("|", 1)[1]) for line in snapshot.splitlines()]
    return sizes[:limit] if limit else sizes


def plan(args):
    if args.asr_count < 1 or args.limit < 0:
        raise SystemExit("ASR partition count must be positive and the asset limit must be nonnegative")
    manifest = json.loads(args.manifest.read_text())
    entries = {item["id"]: item for item in manifest["streams"]}
    if args.stream != "all" and args.stream not in entries:
        raise SystemExit(f"Invalid stream {args.stream!r}. Allowed: all {', '.join(entries)}")
    selected = list(entries) if args.stream == "all" else [args.stream]
    regular, parts, publish = [], [], []
    summary = []

    for stream in selected:
        entry = entries[stream]
        if not args.signatures:
            regular.append(stream)
            continue
        config = json.loads((args.manifest.parent / entry["config"]).read_text())
        primary = config["streams"][0]
        try:
            snapshot = subprocess.check_output([
                "bash", str(Path(__file__).with_name("collect_release_assets.sh")),
                config.get("repo", "k2-fsa/sherpa-onnx"), primary["release_tag"],
            ], text=True)
        except subprocess.CalledProcessError:
            if stream == "asr":
                raise
            print(f"::warning::Could not estimate {stream}; its collect job will fetch the release", file=sys.stderr)
            summary.append(f"| {stream} | unavailable | regular collect |")
            regular.append(stream)
            continue

        sizes = release_sizes(snapshot, args.limit)
        costs = [size * MINUTES_PER_BYTE / (1 if size > LOCK_BYTES else 4) for size in sizes]
        count = args.asr_count if stream == "asr" else 1
        # With at most one asset per part we cannot split an individual download further.
        while count < len(costs) and max(partition_minutes(costs, count)) > TARGET_MINUTES:
            count += 1
        estimates = partition_minutes(costs, count)
        durations = ", ".join(f"{minutes:.0f}" for minutes in estimates)
        summary.append(f"| {stream} | {sum(costs):.0f} | {durations} |")
        if max(estimates) > TARGET_MINUTES:
            print(f"::warning::{stream} has a part above the {TARGET_MINUTES}-minute estimate", file=sys.stderr)
        if count == 1:
            regular.append(stream)
            continue

        args.snapshots.mkdir(parents=True, exist_ok=True)
        (args.snapshots / f"{stream}.txt").write_text(snapshot)
        item = {"stream": stream, "count": count, "structure": primary["structure_file"]}
        publish.append(item)
        parts.extend({**item, "index": index} for index in range(count))

    if len(parts) > 256:
        raise SystemExit("The partition matrix exceeds the GitHub Actions limit of 256 jobs")
    with args.output.open("a") as file:
        print(f"streams={dump(regular)}", file=file)
        print(f"parts={dump(parts)}", file=file)
        print(f"publish={dump(publish)}", file=file)
    if summary:
        write_summary("\n".join([
            "### Signature collection estimates", "",
            "| Stream | Unsplit (min) | Jobs by index (min) |",
            "| --- | ---: | --- |", *summary, "",
        ]))


def write_summary(message):
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if path:
        with Path(path).open("a") as file:
            print(message, file=file)


def read_structure(path):
    blocks = {}
    name = None
    for line in path.read_text().splitlines(keepends=True):
        if line.startswith("# Asset: "):
            name = line.removeprefix("# Asset: ").rstrip("\r\n")
            blocks[name] = [line]
        elif name is not None:
            blocks[name].append(line)
    return blocks


def read_signatures(path, stream):
    data = json.loads(path.read_text())
    if (not isinstance(data, dict) or data.get("schema") != SCHEMA
            or data.get("stream") != stream or not isinstance(data.get("assets"), dict)):
        raise ValueError(f"incompatible signature fixture {path}")
    return data


def write_signatures(path, stream, assets, provisional):
    flag = ',"provisional":true' if provisional else ""
    lines = [f"{dump(name)}:{dump(asset)}" for name, asset in sorted(assets.items())]
    path.write_text(f'{{"schema":{SCHEMA},"stream":{dump(stream)}{flag},"assets":{{\n'
                    + ",\n".join(lines) + "\n}}\n")


def merge(args):
    structure = args.structure
    signature = structure.with_name(structure.name.removesuffix("-structure.txt") + "-signatures.json")
    stream = structure.name.removesuffix("-structure.txt")
    names = list(dict.fromkeys(name for name, _ in read_assets(args.snapshot)))
    selected = names[:args.limit] if args.limit else names
    previous_blocks = read_structure(structure) if structure.exists() else {}
    previous = read_signatures(signature, stream) if signature.exists() else {"assets": {}}
    assets = previous["assets"].copy()
    blocks = previous_blocks.copy()
    provisional = set(assets) if previous.get("provisional") else set()
    missing = []
    for index in range(args.count):
        part = args.artifacts / f"{args.stream}-part-{index}"
        allowed = set(selected[index::args.count])
        try:
            part_blocks = read_structure(part / structure.name)
            part_signatures = read_signatures(part / signature.name, stream)
            part_assets = part_signatures["assets"]
            if (part_blocks.keys() | part_assets.keys()) - allowed:
                raise ValueError("asset outside its assigned partition")
        except (OSError, ValueError) as exc:
            missing.append(index)
            print(f"::warning::{args.stream} partition {index} is missing or invalid: {exc}", file=sys.stderr)
            continue
        blocks.update(part_blocks)
        assets.update(part_assets)
        if part_signatures.get("provisional"):
            provisional.update(part_assets)
        else:
            provisional.difference_update(part_assets)

    available = args.count - len(missing)
    summary = f"### {args.stream} partition publication\n\nAvailable partitions: {available}/{args.count}.\n"
    if missing:
        summary += f"\nMissing or invalid partition indices: {', '.join(map(str, missing))}.\n"
    write_summary(summary)
    if available:
        structure.parent.mkdir(parents=True, exist_ok=True)
        structure.write_text("".join("".join(blocks[name]) for name in names if name in blocks))
        assets = {name: assets[name] for name in names if name in assets}
        write_signatures(signature, stream, assets, bool(provisional & assets.keys()))
    print(available)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    planner = sub.add_parser("plan")
    planner.add_argument("--manifest", type=Path, required=True)
    planner.add_argument("--stream", required=True)
    planner.add_argument("--signatures", action="store_true")
    planner.add_argument("--asr-count", type=int, required=True)
    planner.add_argument("--limit", type=int, default=0)
    planner.add_argument("--snapshots", type=Path, required=True)
    planner.add_argument("--output", type=Path, required=True)
    planner.set_defaults(run=plan)
    publisher = sub.add_parser("merge")
    publisher.add_argument("--artifacts", type=Path, required=True)
    publisher.add_argument("--stream", required=True)
    publisher.add_argument("--count", type=int, required=True)
    publisher.add_argument("--limit", type=int, default=0)
    publisher.add_argument("--snapshot", type=Path, required=True)
    publisher.add_argument("--structure", type=Path, required=True)
    publisher.set_defaults(run=merge)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
