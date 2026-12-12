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

"""Tests for zero-dependency GE ge_proto_*.txt parser (synthetic + real GE dump)."""

from pathlib import Path
import unittest

from ge_ms_advisor.parsers.ge_proto_parser import (
    parse_ge_proto_file,
    parse_ge_proto_text,
)

REAL_PROTO = (
    Path(__file__).resolve().parents[3] / "tests/engines/nn_engine/st/testcase/"
    "graph_optimizer/graph_fusion/pass_fusion_manager/"
    "ge_proto_00017_OptimizeOriginalGraph_FeGraphFusionAfter.txt"
)


class TestGeProtoParser(unittest.TestCase):
    def test_parse_synthetic_edges_attrs_and_dynamic(self):
        proto_text = """
graph {
  name: "DemoGraph"
  attr {
    key: "ge.aicoreNum"
    value { s: "16" }
  }
  op {
    name: "input_x"
    type: "Data"
    stream_id: 0
    output_desc {
      dtype: DT_FLOAT16
      shape { dim: -1 dim: 256 }
      layout: "ND"
    }
  }
  op {
    name: "mm_a"
    type: "MatMul"
    input: "input_x:0"
    stream_id: 0
    attr {
      key: "_cube_vector_core_type"
      value { s: "AIC" }
    }
    attr {
      key: "_stream_label"
      value { s: "grp_a" }
    }
  }
  op {
    name: "vec_b"
    type: "Add"
    input: "input_x:0"
    input: "mm_a:-1"
    stream_id: 0
    attr {
      key: "_cube_vector_core_type"
      value { s: "MIX" }
    }
    attr {
      key: "_mix_is_aiv"
      value { b: true }
    }
    subgraph_name: "sub_0"
  }
}
graph {
  name: "sub_0"
  op {
    name: "sub_add"
    type: "Add"
  }
}
"""
        graphs = parse_ge_proto_text(proto_text, stage_name="Build", sequence_num=10)
        self.assertEqual(len(graphs), 2)
        root, sub = graphs[0], graphs[1]
        self.assertEqual(root.name, "DemoGraph")
        self.assertEqual(root.attrs["ge.aicoreNum"], "16")
        self.assertFalse(root.is_subgraph)
        self.assertTrue(sub.is_subgraph)

        nmap = root.node_map()
        self.assertTrue(nmap["input_x"].has_dynamic_shape)
        self.assertEqual(nmap["mm_a"].core_type, "AIC")
        self.assertEqual(nmap["mm_a"].stream_label, "grp_a")
        self.assertEqual(nmap["vec_b"].core_type, "MIX_AIV")
        self.assertTrue(nmap["vec_b"].has_subgraphs)

        self.assertEqual(len(root.data_edges), 2)
        self.assertEqual(len(root.control_edges), 1)
        self.assertEqual(root.control_edges[0].src, "mm_a")
        self.assertEqual(root.control_edges[0].dst, "vec_b")

    def test_parse_real_ge_proto_file(self):
        if not REAL_PROTO.is_file():
            self.skipTest("Real GE test proto file not found")
        graphs = parse_ge_proto_file(REAL_PROTO)
        self.assertGreaterEqual(len(graphs), 1)
        root = graphs[0]
        self.assertEqual(root.name, "ResNet-50")
        self.assertEqual(root.sequence_num, 17)
        self.assertEqual(root.stage_name, "OptimizeOriginalGraph_FeGraphFusionAfter")
        self.assertGreater(len(root.nodes), 50)
        self.assertGreater(len(root.data_edges), 50)


if __name__ == "__main__":
    unittest.main()
