#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software; you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""Zero-dependency streaming parser for GE ``ge_proto_*.txt`` files.

Supports parsing one or more ``GraphDef`` blocks (main graph + subgraphs)
according to ``ge/graph_metadef/proto/ge_ir.proto``. Preserves data edges,
control edges (``src:-1``), stream ids, tensor shapes/dtypes/layouts, subgraph
references, and relevant string/int/bool/float/list attributes without loading
huge raw weight byte payloads into memory.
"""

from __future__ import annotations

import codecs
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple


# Attributes retained on OpDef and GraphDef for analysis and simulation.
_OP_ATTR_KEEP = frozenset(
    {
        "_cube_vector_core_type",
        "_mix_is_aiv",
        "_stream_label",
        "_rts_label_node",
        "_op_aicore_num",
        "_op_vectorcore_num",
        "_enable_cv_parallel",
        "_mix_is_aiv",
        "_unknown_shape",
        "_is_unknown_shape",
        "_force_unknown_shape",
        "_ge_attr_op_kernel_lib_name",
        "_kernel_lib_name",
        "_datadump_original_op_names",
        "_parent_node_index",
        "op_infer_depends",
        "dst_type",
        "src_format",
        "dst_format",
        "group",
    }
)

_GRAPH_ATTR_KEEP = frozenset(
    {
        "ge.aicoreNum",
        "ge.vectorcoreNum",
        "ge.autoMultistreamParallelMode",
        "_auto_multistream_tuning_mode",
        "_is_unknown_shape",
        "_unknown_shape",
        "_graph_unknown_flag",
        "_dynamic_shape_partitioned",
        "_is_dynamic_shape",
        "_session_graph_id",
        "_root_graph_id",
        "_parent_graph_name",
        "_parent_node_name",
    }
)

_INVALID_STREAM_ID = -1


@dataclass
class GeTensorDesc:
    dtype: str = ""
    layout: str = ""
    shape: List[int] = field(default_factory=list)
    size: int = 0
    origin_format: str = ""
    origin_data_type: str = ""

    @property
    def is_dynamic(self) -> bool:
        return any(dim < 0 for dim in self.shape)


@dataclass
class GeNode:
    name: str
    op_type: str
    node_id: int = -1
    stream_id: int = 0
    inputs: List[str] = field(default_factory=list)
    subgraph_names: List[str] = field(default_factory=list)
    input_descs: List[GeTensorDesc] = field(default_factory=list)
    output_descs: List[GeTensorDesc] = field(default_factory=list)
    attrs: Dict[str, Any] = field(default_factory=dict)
    topo_index: int = 0

    @property
    def core_type(self) -> str:
        raw = self.attrs.get("_cube_vector_core_type")
        if not isinstance(raw, str):
            return "UNKNOWN"
        if raw in {"AIC", "AIV", "MIX_AIC", "MIX_AIV"}:
            return raw
        if raw == "MIX":
            return "MIX_AIV" if self.attrs.get("_mix_is_aiv") is True else "MIX_AIC"
        return "UNKNOWN"

    @property
    def stream_label(self) -> str:
        val = self.attrs.get("_stream_label", "")
        return val if isinstance(val, str) else ""

    @property
    def is_rts_label(self) -> bool:
        return self.attrs.get("_rts_label_node") is True

    @property
    def has_subgraphs(self) -> bool:
        return bool(self.subgraph_names)

    @property
    def has_dynamic_shape(self) -> bool:
        if (
            self.attrs.get("_unknown_shape") is True
            or self.attrs.get("_is_unknown_shape") is True
        ):
            return True
        has_dyn_in = any(td.is_dynamic for td in self.input_descs)
        has_dyn_out = any(td.is_dynamic for td in self.output_descs)
        return has_dyn_in or has_dyn_out


@dataclass(frozen=True)
class GeEdge:
    src: str
    src_port: int
    dst: str
    dst_port: int
    is_control: bool = False


@dataclass
class GeGraph:
    name: str
    source_path: str = ""
    stage_name: str = ""
    sequence_num: int = -1
    graph_id: Optional[int] = None
    nodes: List[GeNode] = field(default_factory=list)
    edges: List[GeEdge] = field(default_factory=list)
    attrs: Dict[str, Any] = field(default_factory=dict)
    graph_inputs: List[str] = field(default_factory=list)
    graph_outputs: List[str] = field(default_factory=list)
    is_subgraph: bool = False

    def node_map(self) -> Dict[str, GeNode]:
        return {node.name: node for node in self.nodes}

    @property
    def data_edges(self) -> List[GeEdge]:
        return [e for e in self.edges if not e.is_control]

    @property
    def control_edges(self) -> List[GeEdge]:
        return [e for e in self.edges if e.is_control]


def _unescape_proto_string(raw: str) -> str:
    """Decode a double-quoted protobuf text string literal."""
    if len(raw) >= 2 and raw[0] == '"' and raw[-1] == '"':
        inner = raw[1:-1]
        if "\\" not in inner:
            return inner
        try:
            return codecs.escape_decode(inner.encode("utf-8"))[0].decode(
                "utf-8", errors="replace"
            )
        except Exception:
            return inner
    return raw


def _parse_int(value: str, default: int = 0) -> int:
    try:
        return int(value)
    except ValueError:
        return default


def _parse_float(value: str, default: float = 0.0) -> float:
    try:
        return float(value)
    except ValueError:
        return default


def _parse_bool(value: str) -> bool:
    return value.strip().lower() == "true"


def _strip_comment_and_trim(line: str) -> str:
    return line.strip()


def _split_kv(line: str) -> Optional[Tuple[str, str]]:
    colon = line.find(":")
    if colon <= 0:
        return None
    key = line[:colon].strip()
    val_start = colon + 1
    val = line[val_start:].strip()
    return key, val


def _count_braces_outside_quotes(line: str) -> Tuple[int, int]:
    opens = 0
    closes = 0
    in_quote = False
    escaped = False
    for ch in line:
        if escaped:
            escaped = False
            continue
        if in_quote:
            if ch == "\\":
                escaped = True
            elif ch == '"':
                in_quote = False
            continue
        if ch == '"':
            in_quote = True
        elif ch == "{":
            opens += 1
        elif ch == "}":
            closes += 1
    return opens, closes


def _parse_input_ref(spec: str) -> Optional[Tuple[str, int, bool]]:
    """Parse ``OpDef.input`` string ``src_name:port`` (``-1`` means control edge)."""
    if not spec:
        return None
    colon = spec.rfind(":")
    if colon <= 0:
        return spec, 0, False
    src_name = spec[:colon]
    port_start = colon + 1
    port_text = spec[port_start:]
    try:
        port = int(port_text)
    except ValueError:
        return spec, 0, False
    return src_name, port, (port < 0)


def _build_edges(nodes: List[GeNode]) -> List[GeEdge]:
    known = {node.name for node in nodes}
    edges: List[GeEdge] = []
    seen: set[Tuple[str, int, str, int, bool]] = set()
    for node in nodes:
        data_port = 0
        for raw_in in node.inputs:
            parsed = _parse_input_ref(raw_in)
            if parsed is None:
                continue
            src_name, src_port, is_control = parsed
            if src_name not in known:
                if not is_control:
                    data_port += 1
                continue
            dst_port = -1 if is_control else data_port
            if not is_control:
                data_port += 1
            key = (src_name, src_port, node.name, dst_port, is_control)
            if key not in seen:
                seen.add(key)
                edges.append(
                    GeEdge(
                        src=src_name,
                        src_port=src_port,
                        dst=node.name,
                        dst_port=dst_port,
                        is_control=is_control,
                    )
                )
    return edges


_FILENAME_META_RE = re.compile(
    r"^ge_proto_(?P<seq>\d+)_(?:aclop_)?(?:graph_(?P<gid>\d+)_)?(?P<stage>.+)$"
)


def extract_filename_metadata(path: str | Path) -> Tuple[int, Optional[int], str]:
    """Extract ``(sequence_num, graph_id, stage_name)`` from current & legacy GE dump names."""
    stem = Path(path).stem
    matched = _FILENAME_META_RE.match(stem)
    if matched:
        seq_num = int(matched.group("seq"))
        gid_raw = matched.group("gid")
        graph_id = int(gid_raw) if gid_raw is not None else None
        return seq_num, graph_id, matched.group("stage")
    prefix = "ge_proto_"
    if stem.startswith(prefix):
        prefix_len = len(prefix)
        rest = stem[prefix_len:]
        parts = rest.split("_", 1)
        if len(parts) == 2 and parts[0].isdigit():
            return int(parts[0]), None, parts[1]
        return -1, None, rest
    return -1, None, stem


def extract_stage_from_filename(path: Path) -> Tuple[int, str]:
    """Extract ``(sequence_num, stage_name)`` from GE dump filename."""
    seq_num, _, stage_name = extract_filename_metadata(path)
    return seq_num, stage_name


def _expand_inline_proto_lines(raw_lines):
    """Split single-line protobuf blocks/pairs into normalized one-statement-per-line stream."""
    kv_pattern = re.compile(r'([A-Za-z_][A-Za-z0-9_]*)\s*:\s*("(?:\\.|[^"\\])*"|\S+)')
    block_tail_pattern = re.compile(r"^(.*?\s)?([A-Za-z_][A-Za-z0-9_]*)\s*:?\s*\{$")
    for raw_line in raw_lines:
        line = _strip_comment_and_trim(raw_line)
        if not line or line.startswith("#"):
            continue
        opens, closes = _count_braces_outside_quotes(line)
        # Fast path: standard multi-line GE dump lines (99.9% of real ge_proto files)
        if (
            (opens == 0 and closes == 0)
            or (
                opens == 1
                and closes == 0
                and line.endswith("{")
                and ":" not in line[:-1]
            )
            or (line == "}")
        ):
            if (
                opens == 0
                and closes == 0
                and line.count(":") > 1
                and not line.endswith('"')
            ):
                matches = kv_pattern.findall(line)
                if len(matches) > 1:
                    for k, v in matches:
                        yield f"{k}: {v}"
                    continue
            yield line
            continue

        # General tokenizer for compact single-line blocks (e.g. `op { name: "x" attr { key: "k" value { s: "v" } } }`)
        tokens: List[str] = []
        buf: List[str] = []
        in_quote = False
        escaped = False
        for ch in line:
            if escaped:
                buf.append(ch)
                escaped = False
                continue
            if in_quote:
                buf.append(ch)
                if ch == "\\":
                    escaped = True
                elif ch == '"':
                    in_quote = False
                continue
            if ch == '"':
                in_quote = True
                buf.append(ch)
            elif ch == "{":
                buf.append("{")
                seg = "".join(buf).strip()
                m = block_tail_pattern.match(seg)
                if m and m.group(1):
                    prefix = m.group(1).strip()
                    if prefix:
                        tokens.append(prefix)
                    tokens.append(f"{m.group(2)} {{")
                else:
                    tokens.append(seg)
                buf = []
            elif ch == "}":
                before = "".join(buf).strip()
                if before:
                    tokens.append(before)
                tokens.append("}")
                buf = []
            else:
                buf.append(ch)
        tail = "".join(buf).strip()
        if tail:
            tokens.append(tail)

        for tok in tokens:
            if tok == "}" or tok.endswith("{"):
                yield tok
            else:
                matches = kv_pattern.findall(tok)
                if matches:
                    for k, v in matches:
                        yield f"{k}: {v}"
                else:
                    yield tok


class _ProtoStreamParser:
    """Fast line-oriented state machine for GE protobuf text format."""

    def __init__(
        self,
        source_path: str = "",
        stage_name: str = "",
        seq_num: int = -1,
        graph_id: Optional[int] = None,
    ) -> None:
        self.source_path = source_path
        self.stage_name = stage_name
        self.seq_num = seq_num
        self.graph_id = graph_id
        self.graphs: List[GeGraph] = []

    def parse_lines(self, lines) -> List[GeGraph]:
        stack: List[Tuple[str, Any]] = []
        skip_depth = 0

        for line in _expand_inline_proto_lines(lines):
            if skip_depth > 0:
                opens, closes = _count_braces_outside_quotes(line)
                skip_depth += opens - closes
                continue

            if line == "}":
                if stack:
                    kind, obj = stack.pop()
                    self._on_block_end(kind, obj, stack)
                continue

            if line.endswith("{"):
                block_name = line[:-1].strip()
                if block_name.endswith(":"):
                    block_name = block_name[:-1].strip()
                skip_depth = self._on_block_start(block_name, stack)
                continue

            kv = _split_kv(line)
            if kv is not None:
                self._on_kv(kv[0], kv[1], stack)

        # Finalize edges and mark subgraphs
        all_subgraph_names = {
            sg_name
            for g in self.graphs
            for node in g.nodes
            for sg_name in node.subgraph_names
        }
        for idx, graph in enumerate(self.graphs):
            for n_idx, node in enumerate(graph.nodes):
                node.topo_index = n_idx
            graph.edges = _build_edges(graph.nodes)
            if idx > 0 and graph.name in all_subgraph_names:
                graph.is_subgraph = True
        return self.graphs

    def _on_block_start(self, block_name: str, stack: List[Tuple[str, Any]]) -> int:
        parent_kind = stack[-1][0] if stack else "root"

        if parent_kind == "root" and block_name == "graph":
            graph = GeGraph(
                name="",
                source_path=self.source_path,
                stage_name=self.stage_name,
                sequence_num=self.seq_num,
                graph_id=self.graph_id,
            )
            stack.append(("graph", graph))
            return 0

        if parent_kind == "graph":
            if block_name == "op":
                stack.append(("op", GeNode(name="", op_type="")))
                return 0
            if block_name == "attr":
                stack.append(
                    ("graph_attr", {"key": "", "value": None, "has_value": False})
                )
                return 0
            return 1  # skip unknown/unneeded graph sub-blocks (e.g. attr_groups)

        if parent_kind == "op":
            if block_name == "attr":
                stack.append(
                    ("op_attr", {"key": "", "value": None, "has_value": False})
                )
                return 0
            if block_name == "input_desc":
                stack.append(("input_desc", GeTensorDesc()))
                return 0
            if block_name == "output_desc":
                stack.append(("output_desc", GeTensorDesc()))
                return 0
            return 1

        if parent_kind in {"op_attr", "graph_attr"}:
            if block_name == "value":
                stack.append(("attr_value", stack[-1][1]))
                return 0
            return 1

        if parent_kind == "attr_value":
            if block_name == "list":
                ctx = stack[-1][1]
                # Only parse list values for kept attributes
                if ctx["key"] in _OP_ATTR_KEEP or ctx["key"] in _GRAPH_ATTR_KEEP:
                    stack.append(("attr_list", {"ctx": ctx, "items": []}))
                    return 0
                return 1
            if block_name == "g":
                # Nested GraphDef inside attr value
                graph = GeGraph(
                    name="",
                    source_path=self.source_path,
                    stage_name=self.stage_name,
                    sequence_num=self.seq_num,
                    is_subgraph=True,
                )
                stack.append(("graph", graph))
                return 0
            # Skip large embedded tensors (t), td, func, etc.
            return 1

        if parent_kind in {"input_desc", "output_desc"}:
            if block_name == "shape":
                stack.append(("td_shape", stack[-1][1]))
                return 0
            if block_name == "attr":
                stack.append(("td_attr", {"td": stack[-1][1], "key": "", "val": ""}))
                return 0
            return 1

        if parent_kind == "td_attr":
            if block_name == "value":
                stack.append(("td_attr_value", stack[-1][1]))
                return 0
            return 1

        return 1

    def _on_kv(self, key: str, raw_val: str, stack: List[Tuple[str, Any]]) -> None:
        if not stack:
            return
        kind, obj = stack[-1]

        if kind == "graph":
            if key == "name":
                obj.name = _unescape_proto_string(raw_val)
            elif key == "input":
                obj.graph_inputs.append(_unescape_proto_string(raw_val))
            elif key == "output":
                obj.graph_outputs.append(_unescape_proto_string(raw_val))
            return

        if kind == "op":
            if key == "name":
                obj.name = _unescape_proto_string(raw_val)
            elif key == "type":
                obj.op_type = _unescape_proto_string(raw_val)
            elif key == "input":
                val = _unescape_proto_string(raw_val)
                if val:
                    obj.inputs.append(val)
            elif key == "stream_id":
                obj.stream_id = _parse_int(raw_val, 0)
            elif key == "id":
                obj.node_id = _parse_int(raw_val, -1)
            elif key == "subgraph_name":
                val = _unescape_proto_string(raw_val)
                if val:
                    obj.subgraph_names.append(val)
            return

        if kind in {"op_attr", "graph_attr"}:
            if key == "key":
                obj["key"] = _unescape_proto_string(raw_val)
            return

        if kind == "attr_value":
            attr_key = obj["key"]
            if attr_key not in _OP_ATTR_KEEP and attr_key not in _GRAPH_ATTR_KEEP:
                return
            if key == "s":
                obj["value"] = _unescape_proto_string(raw_val)
                obj["has_value"] = True
            elif key == "i":
                obj["value"] = _parse_int(raw_val)
                obj["has_value"] = True
            elif key == "f":
                obj["value"] = _parse_float(raw_val)
                obj["has_value"] = True
            elif key == "b":
                obj["value"] = _parse_bool(raw_val)
                obj["has_value"] = True
            return

        if kind == "attr_list":
            if key == "s":
                obj["items"].append(_unescape_proto_string(raw_val))
            elif key == "i":
                obj["items"].append(_parse_int(raw_val))
            elif key == "f":
                obj["items"].append(_parse_float(raw_val))
            elif key == "b":
                obj["items"].append(_parse_bool(raw_val))
            return

        if kind in {"input_desc", "output_desc"}:
            if key == "dtype":
                obj.dtype = raw_val.strip()
            elif key == "layout":
                obj.layout = _unescape_proto_string(raw_val)
            elif key == "size":
                obj.size = _parse_int(raw_val, 0)
            return

        if kind == "td_shape":
            if key == "dim":
                obj.shape.append(_parse_int(raw_val, 0))
            return

        if kind == "td_attr":
            if key == "key":
                obj["key"] = _unescape_proto_string(raw_val)
            return

        if kind == "td_attr_value":
            if key == "s":
                obj["val"] = _unescape_proto_string(raw_val)
            return

    def _on_block_end(self, kind: str, obj: Any, stack: List[Tuple[str, Any]]) -> None:
        if kind == "graph":
            self.graphs.append(obj)
            return

        if kind == "op" and stack and stack[-1][0] == "graph":
            stack[-1][1].nodes.append(obj)
            return

        if kind == "op_attr" and stack and stack[-1][0] == "op":
            if obj["has_value"] and obj["key"] in _OP_ATTR_KEEP:
                stack[-1][1].attrs[obj["key"]] = obj["value"]
            return

        if kind == "graph_attr" and stack and stack[-1][0] == "graph":
            if obj["has_value"] and obj["key"] in _GRAPH_ATTR_KEEP:
                stack[-1][1].attrs[obj["key"]] = obj["value"]
            return

        if kind == "attr_list":
            ctx = obj["ctx"]
            ctx["value"] = obj["items"]
            ctx["has_value"] = True
            return

        if kind == "input_desc" and stack and stack[-1][0] == "op":
            stack[-1][1].input_descs.append(obj)
            return

        if kind == "output_desc" and stack and stack[-1][0] == "op":
            stack[-1][1].output_descs.append(obj)
            return

        if kind == "td_attr":
            if obj["key"] == "origin_format" and obj["val"]:
                obj["td"].origin_format = obj["val"]
            elif obj["key"] == "origin_data_type" and obj["val"]:
                obj["td"].origin_data_type = obj["val"]
            return


def parse_ge_proto_text(
    text: str,
    *,
    source_path: str = "",
    stage_name: str = "",
    sequence_num: int = -1,
    graph_id: Optional[int] = None,
) -> List[GeGraph]:
    """Parse ``ge_proto`` protobuf text into a list of :class:`GeGraph`."""
    parser = _ProtoStreamParser(
        source_path=source_path,
        stage_name=stage_name,
        seq_num=sequence_num,
        graph_id=graph_id,
    )
    return parser.parse_lines(text.splitlines())


def parse_ge_proto_file(path: str | Path) -> List[GeGraph]:
    """Stream-parse a ``ge_proto_*.txt`` file from disk."""
    file_path = Path(path)
    seq_num, graph_id, stage_name = extract_filename_metadata(file_path)
    parser = _ProtoStreamParser(
        source_path=str(file_path),
        stage_name=stage_name,
        seq_num=seq_num,
        graph_id=graph_id,
    )
    with file_path.open("r", encoding="utf-8", errors="replace") as handle:
        return parser.parse_lines(handle)
