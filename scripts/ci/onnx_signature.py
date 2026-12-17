#!/usr/bin/env python3
"""Collect ONNX signatures, schema v1.

A per-asset cache is {"schema":1,"updated_at":"…","files":{"relative/path.onnx":{…}}}.
A fixture is {"schema":1,"stream":"release-tag","assets":{"asset-name":{…}}};
each asset contains updated_at and files. Fixtures store one asset per line.

Each file has status (ok, gitLfsPointer, invalid, or truncated), format (onnx or
ort), and size in bytes. Git LFS pointers include the first line in head.
Successful probes include producer, meta (values capped at 256 characters),
metaLen (full lengths of capped values), and in/out arrays of [name, dtype,
shape]. Dtypes use ONNX names. Dimensions are integers or symbolic strings
("?" for unknown), with null for an unknown shape. ONNX also includes ir,
opset (domain to version), quantOps (operator counts), weights (dtype to
[initializer count, element count]), and external (sorted distinct external
initializer locations). Graph inputs that are also initializers are always
omitted, regardless of IR version. ORT sessions expose metadata and I/O.
"""

import argparse
from collections import Counter, defaultdict
import json
from math import prod
from pathlib import Path, PurePosixPath
import shutil
import struct
import sys
import tarfile
import tempfile


SCHEMA = 1
MODEL_SUFFIXES = {".onnx", ".ort"}
LFS_HEADER = b"version https://git-lfs.github.com/spec/v1"
FATAL_ASSET_EXIT = 42
QUANT_OPS = {
    "DynamicQuantizeLinear", "MatMulNBits", "GatherBlockQuantized",
    "QuantizeLinear", "DequantizeLinear",
}


class FatalAssetError(Exception):
    pass


def is_quant_op(op):
    # Keep this predicate in sync with native IsQuantOp.
    return op.startswith("QLinear") or op.endswith("Integer") or op in QUANT_OPS


def metadata(values):
    return {
        "meta": {key: value[:256] for key, value in values.items()},
        "metaLen": {key: len(value) for key, value in values.items() if len(value) > 256},
    }


def onnx_value(value):
    from onnx import TensorProto

    tensor = value.type.tensor_type
    shape = None
    if tensor.HasField("shape"):
        shape = [
            dim.dim_value if dim.HasField("dim_value") else dim.dim_param or "?"
            for dim in tensor.shape.dim
        ]
    return [value.name, TensorProto.DataType.Name(tensor.elem_type), shape]


def probe_onnx(path):
    import onnx
    from onnx import TensorProto

    model = onnx.load(path, load_external_data=False)
    if not model.HasField("graph"):
        raise ValueError("ONNX graph missing")

    graph = model.graph
    weights = defaultdict(lambda: [0, 0])
    external = set()
    for initializer in graph.initializer:
        count = weights[TensorProto.DataType.Name(initializer.data_type)]
        count[0] += 1
        count[1] += prod(initializer.dims)
        if initializer.data_location == TensorProto.EXTERNAL:
            external.update(item.value for item in initializer.external_data if item.key == "location")

    initializer_names = {item.name for item in graph.initializer}
    return {
        "ir": model.ir_version,
        "producer": model.producer_name,
        "opset": {item.domain or "ai.onnx": item.version for item in model.opset_import},
        **metadata({item.key: item.value for item in model.metadata_props}),
        "in": [onnx_value(item) for item in graph.input if item.name not in initializer_names],
        "out": [onnx_value(item) for item in graph.output],
        "quantOps": Counter(node.op_type for node in graph.node if is_quant_op(node.op_type)),
        "weights": dict(weights),
        "external": sorted(external),
    }


def ort_value(value):
    dtype = value.type
    if dtype.startswith("tensor(") and dtype.endswith(")"):
        dtype = dtype[7:-1].upper()
    else:
        dtype = "UNDEFINED"
    shape = None if value.shape is None else [dim if dim is not None else "?" for dim in value.shape]
    return [value.name, dtype, shape]


def probe_ort(path):
    import onnxruntime as ort

    ort.disable_telemetry_events()
    options = ort.SessionOptions()
    options.log_severity_level = 4
    options.intra_op_num_threads = 1
    options.graph_optimization_level = ort.GraphOptimizationLevel.ORT_DISABLE_ALL
    try:
        session = ort.InferenceSession(str(path), options, providers=["CPUExecutionProvider"])
    except Exception:
        return None
    info = session.get_modelmeta()
    return {
        "producer": info.producer_name,
        **metadata(info.custom_metadata_map),
        "in": [ort_value(item) for item in session.get_inputs()],
        "out": [ort_value(item) for item in session.get_outputs()],
    }


def read_varint(file):
    value = 0
    for shift in range(0, 70, 7):
        byte = file.read(1)
        if not byte:
            raise EOFError
        value |= (byte[0] & 127) << shift
        if byte[0] < 128:
            return value
    raise ValueError("invalid varint")


def onnx_truncated(path, size):
    from onnx import ModelProto

    # Check the outer wire lengths without reading inline weights a second time.
    known_fields = ModelProto.DESCRIPTOR.fields_by_number
    recognized = False
    with path.open("rb") as file:
        try:
            while file.tell() < size:
                tag = read_varint(file)
                number, wire = tag >> 3, tag & 7
                if not number or wire not in (0, 1, 2, 5):
                    return False
                if number in known_fields:
                    field = known_fields[number]
                    expected = 0 if field.type == field.TYPE_INT64 else 2
                    if wire != expected:
                        return False
                    recognized = True
                if wire == 0:
                    read_varint(file)
                    continue
                length = read_varint(file) if wire == 2 else {1: 8, 5: 4}[wire]
                if file.tell() + length > size:
                    return recognized
                file.seek(length, 1)
        except EOFError:
            return recognized
        except ValueError:
            return False
    return False


def probe(path):
    from google.protobuf.message import DecodeError

    size = path.stat().st_size
    fmt = path.suffix[1:]
    result = {"format": fmt, "size": size}
    with path.open("rb") as file:
        head = file.read(128)
    if head.splitlines()[:1] == [LFS_HEADER]:
        return {**result, "status": "gitLfsPointer", "head": LFS_HEADER.decode("ascii")}
    if fmt == "ort":
        if head[4:8] != b"ORTM":
            partial_magic = head[4:8]
            status = "truncated" if partial_magic and b"ORTM".startswith(partial_magic) else "invalid"
            return {**result, "status": status}
        if struct.unpack_from("<I", head)[0] + 4 > size:
            return {**result, "status": "truncated"}
        details = probe_ort(path)
        if details is None:
            return {**result, "status": "invalid"}
        return {**result, **details, "status": "ok"}

    try:
        return {**result, **probe_onnx(path), "status": "ok"}
    except (DecodeError, ValueError):
        status = "truncated" if onnx_truncated(path, size) else "invalid"
        return {**result, "status": status}


def archive_signatures(path, extract_dir, min_free):
    files = {}
    with tarfile.open(path, "r|bz2") as archive:
        for member in archive:
            name = PurePosixPath(member.name)
            if not member.isfile() or name.suffix not in MODEL_SUFFIXES:
                continue
            if name.is_absolute() or ".." in name.parts:
                raise FatalAssetError(f"unsafe model member path: {name}")
            if shutil.disk_usage(extract_dir).free - member.size < min_free:
                raise FatalAssetError(f"disk space floor would be exceeded by {name}")
            # Probe one member at a time and keep archive paths as signature keys.
            with archive.extractfile(member) as source, tempfile.TemporaryDirectory(dir=extract_dir) as work:
                model = Path(work) / name.name
                with model.open("wb") as target:
                    shutil.copyfileobj(source, target)
                files[name.as_posix()] = probe(model)
    return files


def asset_key(name):
    return name.replace("/", "-").replace("\\", "-")


def read_assets(path):
    for line in path.read_text().splitlines():
        if line:
            name, _, updated_at, _ = line.split("|")
            yield name, updated_at


def dump(value):
    return json.dumps(value, ensure_ascii=True, sort_keys=True, separators=(",", ":"))


def cache_entry(entry, updated_at):
    return (
        isinstance(entry, dict)
        and entry.get("schema") == SCHEMA
        and entry.get("updated_at") == updated_at
        and isinstance(entry.get("files"), dict)
    )


def seed_signatures(fixture, cache):
    if not fixture.exists():
        return
    data = json.loads(fixture.read_text())
    if data.get("schema") != SCHEMA or data.get("provisional"):
        return
    for name, asset in data["assets"].items():
        entry = {**asset, "schema": SCHEMA}
        (cache / f"{asset_key(name)}.sig.json").write_text(dump(entry) + "\n")


def aggregate(stream, asset_list, cache, failures_file, previous_fixture):
    failed = set(failures_file.read_text().splitlines()) if failures_file else set()
    previous = {}
    if failed and previous_fixture and previous_fixture.exists():
        previous = json.loads(previous_fixture.read_text())
        if previous.get("schema") != SCHEMA or previous.get("stream") != stream:
            previous = {}
    prior_assets = previous.get("assets", {})
    assets = {}
    reused_provisional = False
    for name, updated_at in read_assets(asset_list):
        if name in failed:
            if name in prior_assets:
                assets[name] = prior_assets[name]
                reused_provisional |= bool(previous.get("provisional"))
            continue
        path = cache / f"{asset_key(name)}.sig.json"
        entry = json.loads(path.read_text())
        if not cache_entry(entry, updated_at):
            raise ValueError(f"stale signature after collecting {name}")
        assets[name] = {"updated_at": updated_at, "files": entry["files"]}
    lines = [f"{dump(name)}:{dump(asset)}" for name, asset in sorted(assets.items())]
    provisional = ',"provisional":true' if reused_provisional else ""
    print(f'{{"schema":{SCHEMA},"stream":{dump(stream)}{provisional},"assets":{{')
    print(",\n".join(lines))
    print("}}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", nargs="?", type=Path, help="model, model directory, or .tar.bz2 archive")
    parser.add_argument("--schema", action="version", version=str(SCHEMA))
    parser.add_argument("--updated-at", default="")
    parser.add_argument("--extract-dir", type=Path)
    parser.add_argument("--min-free-bytes", type=int, default=0)
    parser.add_argument("--seed", nargs=2, type=Path, metavar=("FIXTURE", "CACHE"))
    parser.add_argument("--aggregate", nargs=3, metavar=("STREAM", "ASSET_LIST", "CACHE"))
    parser.add_argument("--failures-file", type=Path)
    parser.add_argument("--previous-fixture", type=Path)
    args = parser.parse_args()

    if args.seed:
        seed_signatures(*args.seed)
        return
    if args.aggregate:
        stream, asset_list, cache = args.aggregate
        aggregate(stream, Path(asset_list), Path(cache), args.failures_file, args.previous_fixture)
        return
    if args.path is None:
        parser.error("a model, directory, or archive is required")

    path = args.path
    if path.is_dir():
        files = {
            model.relative_to(path).as_posix(): probe(model)
            for model in sorted(path.rglob("*"))
            if model.is_file() and not model.is_symlink() and model.suffix in MODEL_SUFFIXES
        }
    elif path.suffix in MODEL_SUFFIXES:
        files = {path.name: probe(path)}
    elif path.name.endswith(".tar.bz2"):
        with tempfile.TemporaryDirectory(dir=args.extract_dir) as extract_dir:
            files = archive_signatures(path, extract_dir, args.min_free_bytes)
    else:
        parser.error(f"unsupported model path: {path}")
    print(dump({"schema": SCHEMA, "updated_at": args.updated_at, "files": files}))


if __name__ == "__main__":
    try:
        main()
    except FatalAssetError as exc:
        print(f"::error::{exc}", file=sys.stderr)
        sys.exit(FATAL_ASSET_EXIT)
