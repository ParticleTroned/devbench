"""Game-independent checks for the inspect contract and offline NIF comparison."""

import importlib.util
import json
import struct
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("compare_skin_partitions", ROOT / "scripts/compare_skin_partitions.py")
compare = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(compare)


def nif(stream=100, partition=2):
    def string(value):
        return struct.pack("<I", len(value)) + value

    blocks = [
        struct.pack("<III", 0, 1, 0xFFFFFFFF) + bytes(80) + struct.pack("<I", 1),
        struct.pack("<II", 0, partition),
        struct.pack("<IIIQ", 2, 48, 16, 0) + bytes(48)
        + struct.pack("<5H", 3, 1, 1, 0, 4) + bytes(2 + 14 + 6) + bytes(24),
    ]
    return (
        b"Gamebryo File Format, Version 20.2.0.7\n"
        + struct.pack("<IBIII3xH", 0x14020007, 1, 12, 3, stream, 3)
        + string(b"BSTriShape") + string(b"BSDismemberSkinInstance") + string(b"NiSkinPartition")
        + struct.pack("<3H3I", 0, 1, 2, *map(len, blocks))
        + struct.pack("<II", 1, 6) + string(b"Sleeve") + bytes(4)
        + b"".join(blocks) + struct.pack("<II", 1, 0)
    )


def page(offset, rows, attempted):
    end = offset + len(rows)
    return {
        "source": "devbench",
        "skinPartitions": {
            "id": 7, "pid": 88, "frame": 45, "state": "complete", "filter": "sleeve",
            "offset": offset, "nextOffset": end if end < attempted else None, "rows": rows,
            "attempted": attempted, "incomplete": False,
        },
    }


def row(**overrides):
    return {
        "mesh": 1, "setup": 2, "pass": "main", "target": 3, "cascade": -1, "technique": 4,
        "shape": "Sleeve", "nameTruncated": False, "runtimePartitions": 3,
        "partition": 0, "submitted": True, **overrides,
    }


def test_fallback_contract():
    tools = json.loads((ROOT / "bridge/src/tools-fallback.json").read_text(encoding="utf-8"))["tools"]
    inspect = next(tool for tool in tools if tool["name"] == "inspect")
    assert "skinPartitions.action" in inspect["description"]
    schema = inspect["inputSchema"]["properties"]["skinPartitions"]
    assert schema["required"] == ["action"]
    assert schema["additionalProperties"] is False
    props = schema["properties"]
    assert props["action"]["enum"] == ["start", "read", "cancel"]
    assert props["limit"]["maximum"] == 256
    assert props["offset"]["maximum"] == 8192
    assert props["filter"]["maxLength"] == 128


def test_comparison_across_pages(tmp_path, monkeypatch, capsys):
    model = tmp_path / "armor.nif"
    model.write_bytes(nif())
    pages = [
        page(0, [row(), row(partition=1, submitted=False)], 6),
        page(2, [row(), row(partition=1), row(setup=3), row(mesh=2, setup=4)], 6),
    ]
    paths = [tmp_path / f"part{i}.json" for i in range(len(pages))]
    for path, data in zip(paths, pages):
        path.write_text(json.dumps(data), encoding="utf-8")
    monkeypatch.setattr("sys.argv", ["compare_skin_partitions.py", str(model), *map(str, paths)])
    compare.main()
    first, second, clone = json.loads(capsys.readouterr().out)
    assert (first["nifPartitions"], first["runtimePartitions"], first["partitionDelta"]) == (2, 3, 1)
    assert (first["attempted"], first["submitted"], first["repeated"]) == (4, 3, 1)
    assert first["submittedIndices"] == [0, 1]
    assert first["nifNonemptyPartitions"] == 1
    assert first["submittedDelta"] == 2
    assert first["skipped"] == 1
    assert second["repeated"] == clone["repeated"] == 0


@pytest.mark.parametrize("data", [nif(stream=83), nif()[:-1], nif(partition=0), nif(partition=4), nif() + b"x"])
def test_bad_nif(data):
    with pytest.raises(ValueError):
        compare.nif_counts(data)


@pytest.mark.parametrize("field, value", [
    ("incomplete", True), ("state", "capturing"), ("frame", 99), ("pid", 9),
    ("offset", 0), ("nextOffset", 2), ("filter", ""), ("id", 1), ("rows", []), ("frame", 0), ("attempted", True),
])
def test_bad_page(field, value):
    pages = [page(0, [row()], 2), page(1, [row()], 2)]
    pages[1]["skinPartitions"][field] = value
    with pytest.raises(ValueError):
        compare.compare({"Sleeve": [(2, 1)]}, pages)


@pytest.mark.parametrize("values", [
    {"nameTruncated": True}, {"setup": None}, {"partition": 3}, {"shape": "Sleeves"},
    {"submitted": "false"}, {"partition": 1.5},
])
def test_uncertain_match(values):
    with pytest.raises(ValueError):
        compare.compare({"Sleeve": [(2, 1)]}, [page(0, [row(**values)], 1)])


def test_missing_page_and_ambiguous_names():
    with pytest.raises(ValueError, match="missing"):
        compare.compare({"Sleeve": [(2, 1)]}, [page(0, [row()], 2)])
    with pytest.raises(ValueError, match="ambiguous"):
        compare.compare({"Sleeve": [(2, 1), (3, 2)]}, [page(0, [row()], 1)])


def test_partition_table_requires_complete_records():
    table = struct.pack("<IIIQ", 1, 0, 0, 0) + bytes(24)
    assert compare.partition_counts(table) == (1, 0)
    with pytest.raises(ValueError):
        compare.partition_counts(table + b"x")
    with pytest.raises(ValueError):
        compare.partition_counts(table[:20] + struct.pack("<HH", 3, 1) + bytes(20))
