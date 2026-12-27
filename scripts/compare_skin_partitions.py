"""Compare a single full-profile DevBench skin partition capture with an SSE-format NIF."""

import argparse
import json
import struct
from collections import defaultdict
from pathlib import Path


class Reader:
    """Bound each read to the current file or block."""

    def __init__(self, data):
        self.data = memoryview(data)

    def take(self, size):
        if not 0 <= size <= len(self.data):
            raise ValueError("truncated NIF block")
        part, self.data = self.data[:size], self.data[size:]
        return part

    def integer(self, size=4):
        return int.from_bytes(self.take(size), "little")

    def text(self):
        size = self.integer()
        if size > 65536:
            raise ValueError("oversized NIF string")
        return bytes(self.take(size)).rstrip(b"\0").decode("utf-8", "strict")


def partition_counts(block):
    """Count populated slots by walking each stream-100 partition, including its variable arrays."""
    table = Reader(block)
    slots, size, stride, _ = struct.unpack("<IIIQ", table.take(20))
    table.take(size)
    if slots > 65536 or slots * 24 > len(table.data) or (size and (not stride or size % stride)):
        raise ValueError("invalid NIF partition header")
    populated = 0
    for _ in range(slots):
        vertices, triangles, bones, strips, _ = struct.unpack("<5H", table.take(10))
        table.take(2 * bones)
        if table.integer(1):
            table.take(2 * vertices)
        if table.integer(1):
            table.take(16 * vertices)
        lengths = table.take(2 * strips)
        if table.integer(1):
            indices = sum(n for n, in struct.iter_unpack("<H", lengths)) if strips else 3 * triangles
            table.take(2 * indices)
        if table.integer(1):
            table.take(4 * vertices)
        # LOD, global vertex buffer flag, descriptor and the SSE triangle copy.
        table.take(10 + 6 * triangles)
        populated += bool(triangles)
    if table.data:
        raise ValueError("unexpected data after NIF partitions")
    return slots, populated


def nif_counts(data):
    """Follow shape -> skin instance -> NiSkinPartition. Slots can include empty partitions."""
    src = Reader(data)
    header = b"Gamebryo File Format, Version 20.2.0.7\n"
    if src.take(len(header)) != header:
        raise ValueError("expected a Gamebryo 20.2.0.7 NIF")
    version, endian, user, count, stream = struct.unpack("<IBIII", src.take(17))
    if (version, endian, user, stream) != (0x14020007, 1, 12, 100) or not 0 < count <= 65536:
        raise ValueError("expected a Skyrim SE/AE/VR NIF with stream version 100")
    for _ in range(3):
        src.take(src.integer(1))
    types = [src.text() for _ in range(src.integer(2))]
    indices = [src.integer(2) for _ in range(count)]
    if any(index >= len(types) for index in indices):
        raise ValueError("invalid NIF block type")
    kinds = [types[index] for index in indices]
    sizes = [src.integer() for _ in range(count)]
    strings, _ = struct.unpack("<II", src.take(8))
    if strings > 65536:
        raise ValueError("oversized NIF string table")
    names = [src.text() for _ in range(strings)]
    src.take(src.integer() * 4)
    blocks = [src.take(size) for size in sizes]
    src.take(src.integer() * 4)
    if src.data:
        raise ValueError("unexpected data after NIF roots")

    tables = {}
    counts = defaultdict(list)
    for kind, block in zip(kinds, blocks):
        if kind not in {"BSTriShape", "BSSubIndexTriShape", "BSDynamicTriShape", "BSMeshLODTriShape"}:
            continue
        shape = Reader(block)
        name = shape.integer()
        # Extra data refs, controller, flags, transform, collision ref and bounding sphere.
        shape.take(4 * shape.integer() + 80)
        skin = shape.integer()
        if skin == 0xFFFFFFFF or name == 0xFFFFFFFF:
            continue
        if name >= len(names) or skin >= count or kinds[skin] not in {"NiSkinInstance", "BSDismemberSkinInstance"}:
            raise ValueError("shape has an invalid skin reference")
        instance = Reader(blocks[skin])
        instance.take(4)
        partition = instance.integer()
        if partition == 0xFFFFFFFF:
            continue
        if partition >= count or kinds[partition] != "NiSkinPartition":
            raise ValueError("skin has an invalid partition reference")
        if partition not in tables:
            tables[partition] = partition_counts(blocks[partition])
        counts[names[name]].append(tables[partition])
    return counts


def compare(counts, pages):
    """Keep distinct geometry instances and setup invocations separate within a capture."""
    if not pages or len(pages) > 8192:
        raise ValueError("expected between 1 and 8192 capture pages")
    groups = {}
    identity = None
    offset = 0
    for reply in pages:
        page = reply["skinPartitions"]
        if reply["source"] != "devbench" or page["state"] != "complete" or page["incomplete"] is not False:
            raise ValueError("a complete, fully attributed DevBench capture is required")
        if any(type(page[k]) is not int or page[k] < 1 for k in ("id", "pid", "frame", "attempted")):
            raise ValueError("invalid capture identity or attempt count")
        key = (page["pid"], page["id"], page["frame"], page["filter"], page["attempted"])
        if identity is None:
            identity = key
        if identity != key or type(page["offset"]) is not int or page["offset"] != offset or offset is None:
            raise ValueError("mixed, missing or out-of-order capture pages")
        rows = page["rows"]
        if not isinstance(rows, list) or not 1 <= len(rows) <= 256 or not 1 <= page["attempted"] <= 8192:
            raise ValueError("empty page or capture exceeds DevBench bounds")
        offset += len(rows)
        if offset > page["attempted"] or page["nextOffset"] != (offset if offset < page["attempted"] else None):
            raise ValueError("invalid page length or continuation")
        offset = page["nextOffset"]
        for row in rows:
            name = row["shape"]
            if row["nameTruncated"] or not name or name not in counts:
                continue
            if len(counts[name]) != 1:
                raise ValueError(f"ambiguous NIF shape name: {name}")
            if (type(row["submitted"]) is not bool
                    or any(type(row[key]) is not int for key in ("mesh", "setup", "partition", "runtimePartitions"))
                    or row["setup"] <= 0 or row["mesh"] <= 0
                    or not 0 <= row["partition"] < row["runtimePartitions"] <= 0xFFFFFFFF):
                raise ValueError("invalid runtime partition attribution")
            slots, populated = counts[name][0]
            scope = (row["mesh"], row["setup"], row["pass"], row["cascade"], row["target"])
            group = groups.setdefault(scope, {
                "shape": name, "mesh": row["mesh"], "setup": row["setup"], "pass": row["pass"],
                "cascade": row["cascade"], "target": row["target"], "technique": row["technique"],
                "nifPartitions": slots, "nifNonemptyPartitions": populated,
                "runtimePartitions": row["runtimePartitions"],
                "attempted": 0, "submitted": 0, "repeated": 0, "submittedIndices": set(),
            })
            if (name != group["shape"] or group["runtimePartitions"] != row["runtimePartitions"]
                    or group["technique"] != row["technique"]):
                raise ValueError("shape or partition count changed within a setup")
            group["attempted"] += 1
            if row["submitted"]:
                group["submitted"] += 1
                group["repeated"] += int(row["partition"] in group["submittedIndices"])
                group["submittedIndices"].add(row["partition"])
    if offset is not None:
        raise ValueError("missing capture pages")
    if not groups:
        raise ValueError("no complete shape names matched the supplied NIF")
    for group in groups.values():
        group["submittedIndices"] = sorted(group["submittedIndices"])
        group["skipped"] = group["attempted"] - group["submitted"]
        group["submittedDelta"] = group["submitted"] - group["nifNonemptyPartitions"]
        group["partitionDelta"] = group["runtimePartitions"] - group["nifPartitions"]
    return list(groups.values())


def read_limited(path, limit):
    with path.open("rb") as f:
        data = f.read(limit + 1)
    if len(data) > limit:
        raise ValueError(f"file too large: {path.name}")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("nif", type=Path)
    parser.add_argument("pages", type=Path, nargs="+", help="inspect results in offset order")
    args = parser.parse_args()
    try:
        counts = nif_counts(read_limited(args.nif, 64 << 20))
        if len(args.pages) > 8192 or sum(p.stat().st_size for p in args.pages) > 32 << 20:
            raise ValueError("capture exceeds 8192 pages or 32 MiB")
        pages = [json.loads(read_limited(p, 1 << 20)) for p in args.pages]
        print(json.dumps(compare(counts, pages), indent=2))
    except (OSError, ValueError, IndexError, KeyError, TypeError, RecursionError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
