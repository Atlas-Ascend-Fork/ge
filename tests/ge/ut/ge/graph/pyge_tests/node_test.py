#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# -------------------------------------------------------------------
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

"""
Node 功能测试 - 使用 pytest 框架
测试 ge.graph.node.py 中的 Node 类的各种功能
"""

import ctypes
from typing import List

import pytest

# 需要添加 ge 到 Python 路径，否则会报错
try:
    from ge.es.graph_builder import GraphBuilder
    from ge.es.ut_test import Add
    from ge.graph import Graph, Node, Tensor, TensorDesc
    from ge.graph.types import DataType, Format
except ImportError as e:
    pytest.skip(f"无法导入 ge 模块: {e}", allow_module_level=True)


class TestNode:
    """Node 功能测试类"""

    @pytest.fixture
    def builder(self):
        """创建 GraphBuilder 实例的 fixture"""
        return GraphBuilder("test_graph")

    @pytest.fixture
    def graph(self, builder):
        """创建 Graph 实例的 fixture"""
        # 创建输入节点
        input_tensor = builder.create_input(
            index=0,
            name="test_input",
            data_type=DataType.DT_FLOAT,
            shape=[1, 3, 224, 224],
        )

        # 创建常量节点
        const_tensor = builder.create_const_float(1.0)

        add_tensor = Add(input_tensor, const_tensor)

        # 设置输出
        builder.set_graph_output(add_tensor, 0)

        # 构建图
        return builder.build_and_reset()

    @pytest.fixture
    def node(self, graph):
        """创建 Node 实例的 fixture"""
        # 从图中获取所有节点
        nodes = graph.get_all_nodes()
        assert isinstance(nodes, list)
        assert len(nodes) > 0

        return next(node for node in nodes if node.type == "Add")

    @pytest.fixture
    def node_first(self, graph):
        """创建 Node 实例的 fixture"""
        # 从图中获取所有节点
        nodes = graph.get_all_nodes()
        assert isinstance(nodes, list)
        assert len(nodes) > 0

        # 返回第一个节点用于测试
        return nodes[0]

    @staticmethod
    def test_get_and_update_input_desc(graph):
        """测试获取和更新输入 TensorDesc"""
        net_output = next(
            node for node in graph.get_all_nodes() if node.type == "NetOutput"
        )
        desc = net_output.get_input_desc(0)
        assert isinstance(desc, TensorDesc)
        shape = desc.get_shape()
        assert isinstance(shape, list)
        assert shape == []
        assert desc.get_format() == Format.FORMAT_ND
        assert desc.get_data_type() == DataType.DT_FLOAT

        desc.set_shape([1, 3, 224, 224])
        desc.set_format(Format.FORMAT_NCHW)
        desc.set_data_type(DataType.DT_INT32)
        net_output.update_input_desc(0, desc)
        updated = net_output.get_input_desc(0)

        updated_shape = updated.get_shape()
        assert isinstance(updated_shape, list)
        assert updated_shape == [1, 3, 224, 224]
        assert updated_shape.get_shape_size() == 3 * 224 * 224
        assert updated_shape.is_unknown_shape() is False
        assert updated.get_format() == Format.FORMAT_NCHW
        assert updated.get_data_type() == DataType.DT_INT32

    @staticmethod
    def test_get_and_update_output_desc(graph):
        """测试获取和更新输出 TensorDesc"""
        data_node = next(node for node in graph.get_all_nodes() if node.type == "Data")
        desc = data_node.get_output_desc(0)
        assert isinstance(desc, TensorDesc)
        shape = desc.get_shape()
        assert isinstance(shape, list)
        assert shape == [1, 3, 224, 224]
        assert shape.get_shape_size() == 3 * 224 * 224
        assert shape.is_unknown_shape() is False
        assert desc.get_format() == Format.FORMAT_ND
        assert desc.get_data_type() == DataType.DT_FLOAT

        new_desc = TensorDesc([1, 3, -1, 224], Format.FORMAT_NCHW, DataType.DT_INT32)
        new_desc.set_origin_format(Format.FORMAT_NHWC)
        data_node.update_output_desc(0, new_desc)
        updated = data_node.get_output_desc(0)
        updated_shape = updated.get_shape()
        assert isinstance(updated_shape, list)
        assert updated_shape == [1, 3, -1, 224]
        assert updated_shape.get_shape_size() == -1
        assert updated_shape.is_unknown_shape() is True
        assert updated.get_format() == Format.FORMAT_NCHW
        assert updated.get_data_type() == DataType.DT_INT32

    @staticmethod
    def test_desc_invalid_args(node):
        """测试 TensorDesc 接口无效参数"""
        with pytest.raises(TypeError, match="Input index must be an integer"):
            node.get_input_desc("0")
        with pytest.raises(TypeError, match="Output index must be an integer"):
            node.get_output_desc("0")
        with pytest.raises(TypeError, match="tensor_desc must be a TensorDesc"):
            node.update_input_desc(0, "desc")
        with pytest.raises(TypeError, match="tensor_desc must be a TensorDesc"):
            node.update_output_desc(0, "desc")

    def test_node_create_from_array(self, graph):
        """测试从数组创建 Node 对象"""
        # 从图中获取所有节点
        nodes = graph.get_all_nodes()  # 内部调用create_from_array
        # 验证节点列表
        assert isinstance(nodes, list)
        assert len(nodes) > 0
        for node in nodes:
            assert isinstance(node, Node)

    def test_node_name_property(self, node):
        """测试 Node name 属性"""
        name = node.name
        assert isinstance(name, str)
        assert len(name) > 0  # 节点名称不应为空

    def test_node_set_name(self, node):
        """测试 Node.set_name 重命名及读回一致性"""
        new_name = "my_fused_node"
        node.set_name(new_name)
        assert node.name == new_name

    def test_node_set_name_invalid_type(self, node):
        """测试 Node.set_name 非字符串入参抛 TypeError"""
        with pytest.raises(TypeError):
            node.set_name(123)

    def test_node_set_name_failure(self, node, monkeypatch):
        """测试 Node.set_name 底层失败时抛 RuntimeError"""
        from ge._capi.pygraph_wrapper import graph_lib

        monkeypatch.setattr(graph_lib, "GeApiWrapper_GNode_SetName", lambda *_: 1)
        with pytest.raises(RuntimeError):
            node.set_name("will_fail")

    def test_node_type_property(self, node):
        """测试 Node type 属性"""
        node_type = node.type
        assert isinstance(node_type, str)
        assert len(node_type) > 0  # 节点类型不应为空

    def test_subgraph_instance_query_without_subgraphs(self, node):
        assert node._has_subgraph_instances() is False

    @pytest.mark.parametrize("load_from_air", [False, True])
    def test_set_subgraph_registers_independent_graph(
        self, graph, node, tmp_path, load_from_air
    ):
        builder = GraphBuilder("branch")
        builder.set_graph_output(builder.create_const_int64(1), 0)
        subgraph = builder.build_and_reset()
        if load_from_air:
            air_file = str(tmp_path / "branch.air")
            subgraph.save_to_air(air_file)
            subgraph = Graph("loaded_branch")
            subgraph.load_from_air(air_file)

        with pytest.raises(RuntimeError, match="Failed to add subgraph"):
            graph.add_subgraph(subgraph)

        node.set_subgraph("branch", subgraph)

        assert node._has_subgraph_instances()
        registered = graph.get_subgraph(subgraph.name)
        assert registered is not None
        assert [child.name for child in graph.get_all_subgraphs()] == [subgraph.name]
        registered_nodes = registered.get_direct_nodes()
        branch_nodes = {child.get_native_identity() for child in registered_nodes}
        assert branch_nodes
        all_nodes = graph.get_all_nodes()
        assert branch_nodes <= {child.get_native_identity() for child in all_nodes}

    def test_set_subgraphs_registers_independent_graphs(self, graph, node):
        node.set_subgraphs("branches", [Graph("first"), Graph("second")])

        assert [child.name for child in graph.get_all_subgraphs()] == [
            "first",
            "second",
        ]
        assert node._has_subgraph_instances()

    def test_set_subgraphs_reports_native_duplicate_name_failure(self, graph, node):
        with pytest.raises(RuntimeError, match="Failed to bind subgraphs"):
            node.set_subgraphs("branches", [Graph("first"), Graph("first")])
        assert [child.name for child in graph.get_all_subgraphs()] == ["first"]

    def test_set_subgraph_validates_arguments(self, node):
        with pytest.raises(TypeError, match="subgraph_ir_name must be a string"):
            node.set_subgraph(None, Graph("branch"))
        with pytest.raises(TypeError, match="subgraph must be a Graph"):
            node.set_subgraph("branch", None)
        with pytest.raises(
            TypeError, match="subgraphs must be a list of Graph objects"
        ):
            node.set_subgraphs("branches", [Graph("branch"), None])

    def test_subgraph_instance_query_custom_call(self, builder):
        from es_ut_test import phony_If

        subgraphs = []
        for name in ("then_graph", "else_graph"):
            sub_builder = GraphBuilder(name)
            sub_builder.set_graph_output(sub_builder.create_const_int64(1), 0)
            subgraphs.append(sub_builder.build_and_reset())
        outputs = phony_If(builder.create_input(0), [1, 2], 1, *subgraphs)
        builder.set_graph_output(outputs[0], 0)
        graph = builder.build_and_reset()
        call_node = next(
            node for node in graph.get_direct_nodes() if node.type == "phony_If"
        )

        assert call_node._has_subgraph_instances() is True
        # The OpDesc instance names still protect the call after graph detachment.
        graph.remove_subgraph("then_graph")
        graph.remove_subgraph("else_graph")
        assert graph.get_all_subgraphs() == []
        assert call_node._has_subgraph_instances() is True

    def test_subgraph_instance_query_failure(self, node, monkeypatch):
        from ge._capi.pygraph_wrapper import graph_lib

        monkeypatch.setattr(
            graph_lib, "GeApiWrapper_GNode_HasSubgraphInstances", lambda *_: 1
        )
        with pytest.raises(
            RuntimeError, match="Failed to query Node subgraph instances"
        ):
            node._has_subgraph_instances()

    def test_subgraph_instance_query_invalid_native_arguments(self, node):
        from ge._capi.pygraph_wrapper import graph_lib

        has_instances = ctypes.c_bool()
        assert (
            graph_lib.GeApiWrapper_GNode_HasSubgraphInstances(
                None, ctypes.byref(has_instances)
            )
            != 0
        )
        assert (
            graph_lib.GeApiWrapper_GNode_HasSubgraphInstances(node._handle, None) != 0
        )

    def test_get_in_control_nodes(self, node):
        """测试获取输入控制节点"""
        control_nodes = node.get_in_control_nodes()
        assert isinstance(control_nodes, list)
        assert len(control_nodes) == 0  # 控制节点当前为空

    def test_get_out_control_nodes(self, node):
        """测试获取输出控制节点"""
        control_nodes = node.get_out_control_nodes()
        assert isinstance(control_nodes, list)
        assert len(control_nodes) == 0  # 控制节点当前为空

    def test_get_in_data_nodes_and_port_indexes(self, node):
        """测试获取输入数据节点和端口索引"""
        in_node, port_index = node.get_in_data_nodes_and_port_indexes(0)
        assert isinstance(in_node, Node)
        assert isinstance(port_index, int)
        assert in_node.type == "Data"
        assert port_index == 0

    def test_get_in_data_nodes_and_port_indexes_invalid_index(self, node):
        """测试获取输入数据节点无效索引"""
        with pytest.raises(TypeError, match="Input index must be an integer"):
            node.get_in_data_nodes_and_port_indexes("invalid")

    def test_get_out_data_nodes_and_port_indexes(self, node_first):
        """测试获取输出数据节点和端口索引"""
        out_data_nodes_and_port_indexes = (
            node_first.get_out_data_nodes_and_port_indexes(0)
        )
        assert isinstance(out_data_nodes_and_port_indexes, List)
        out_node, port_index = out_data_nodes_and_port_indexes[0]
        assert isinstance(port_index, int)
        assert isinstance(out_node, Node)
        assert out_node.type == "Add"
        assert port_index == 0

    def test_get_out_data_nodes_and_port_indexes_error(self, node_first):
        handle = node_first._handle
        try:
            with pytest.raises(
                RuntimeError, match="Failed to get output data node for index 0"
            ):
                node_first._handle = ctypes.c_void_p(None)
                node_first.get_out_data_nodes_and_port_indexes(0)
        finally:
            node_first._handle = handle

    def test_get_out_data_nodes_and_port_indexes_invalid_index(self, node):
        """测试获取输出数据节点无效索引"""
        with pytest.raises(TypeError, match="Output index must be an integer"):
            node.get_out_data_nodes_and_port_indexes("invalid")

    def test_get_attr(self, node):
        """测试获取属性"""
        # 先设置一个属性
        node.set_attr("test_attr", "test_value")

        # 获取属性
        retrieved_attr = node.get_attr("test_attr")
        assert retrieved_attr == "test_value"

    def test_get_tensor_attr_for_const_value(self, graph):
        """测试获取 Const.value Tensor 属性"""
        const_node = next(
            node for node in graph.get_all_nodes() if node.type == "Const"
        )
        const_value = const_node.get_attr("value")
        assert isinstance(const_value, Tensor)
        assert const_value.data_type == DataType.DT_FLOAT
        assert const_value.shape == []
        assert const_value.data == 1.0

    def test_get_attr_invalid_key(self, node):
        """测试获取无效键属性"""
        with pytest.raises(TypeError, match="Attribute key must be a string"):
            node.get_attr(123)

    def test_set_attr(self, node):
        """测试设置属性"""

        # 设置属性
        node.set_attr("test_attr", "test_value")

        # 验证设置成功
        retrieved_attr = node.get_attr("test_attr")
        assert retrieved_attr == "test_value"

    def test_set_attr_invalid_key(self, node):
        """测试设置无效键属性"""

        with pytest.raises(TypeError, match="Attribute key must be a string"):
            node.set_attr(123, "test_value")

    def test_get_input_attr(self, node):
        """测试获取输入属性"""
        # 先设置一个输入属性
        node.set_input_attr("input_attr", 0, "input_value")

        # 获取输入属性
        retrieved_attr = node.get_input_attr("input_attr", 0)
        assert retrieved_attr == "input_value"

    def test_get_input_attr_invalid_attr_name(self, node):
        """测试获取输入属性无效属性名"""
        with pytest.raises(TypeError, match="Attribute name must be a string"):
            node.get_input_attr(123, 0)

    def test_get_input_attr_invalid_index(self, node):
        """测试获取输入属性无效索引"""
        with pytest.raises(TypeError, match="Input index must be an integer"):
            node.get_input_attr("attr", "invalid")

    def test_set_input_attr(self, node):
        """测试设置输入属性"""

        # 设置输入属性
        node.set_input_attr("input_attr", 0, "input_value")

        # 验证设置成功
        retrieved_attr = node.get_input_attr("input_attr", 0)
        assert retrieved_attr == "input_value"

    def test_set_input_attr_invalid_attr_name(self, node):
        """测试设置输入属性无效属性名"""

        with pytest.raises(TypeError, match="Attribute name must be a string"):
            node.set_input_attr(123, 0, "input_value")

    def test_set_input_attr_invalid_index(self, node):
        """测试设置输入属性无效索引"""

        with pytest.raises(TypeError, match="Input index must be an integer"):
            node.set_input_attr("attr", "invalid", "input_value")

    def test_get_output_attr(self, node):
        """测试获取输出属性"""
        # 先设置一个输出属性
        node.set_output_attr("output_attr", 0, "output_value")

        # 获取输出属性
        retrieved_attr = node.get_output_attr("output_attr", 0)
        assert retrieved_attr == "output_value"

    def test_get_output_attr_invalid_attr_name(self, node):
        """测试获取输出属性无效属性名"""
        with pytest.raises(TypeError, match="Attribute name must be a string"):
            node.get_output_attr(123, 0)

    def test_get_output_attr_invalid_index(self, node):
        """测试获取输出属性无效索引"""
        with pytest.raises(TypeError, match="Output index must be an integer"):
            node.get_output_attr("attr", "invalid")

    def test_set_output_attr(self, node):
        """测试设置输出属性"""

        # 设置输出属性
        node.set_output_attr("output_attr", 0, "output_value")

        # 验证设置成功
        assert node.get_output_attr("output_attr", 0) == "output_value"

    def test_set_output_attr_invalid_attr_name(self, node):
        """测试设置输出属性无效属性名"""

        with pytest.raises(TypeError, match="Attribute name must be a string"):
            node.set_output_attr(123, 0, "output_value")

    def test_set_output_attr_invalid_index(self, node):
        """测试设置输出属性无效索引"""

        with pytest.raises(TypeError, match="Output index must be an integer"):
            node.set_output_attr("attr", "invalid", "output_value")

    def test_node_attr_operations_with_different_types(self, node):
        """测试不同属性类型的操作"""
        # 测试字符串属性
        node.set_attr("str_attr", "hello")
        retrieved_str = node.get_attr("str_attr")
        assert retrieved_str == "hello"

        # 测试整数属性
        node.set_attr("int_attr", 42)
        retrieved_int = node.get_attr("int_attr")
        assert retrieved_int == 42

        # 测试浮点数属性
        node.set_attr("float_attr", 3.14)
        retrieved_float = node.get_attr("float_attr")
        assert abs(retrieved_float - 3.14) < 1e-6

        # 测试布尔属性
        node.set_attr("bool_attr", True)
        retrieved_bool = node.get_attr("bool_attr")
        assert retrieved_bool is True

    def test_get_inputs_size(self, node):
        # 获取输入数量
        inputs_size = node.get_inputs_size()

        # 测试输入数量
        assert inputs_size > 0

    def test_get_outputs_size(self, node):
        # 获取输出数量
        outputs_size = node.get_outputs_size()

        # 测试输出数量
        assert outputs_size > 0

    def test_has_attr(self, node):
        # 设置属性
        node.set_attr("test_attr", "test_value")

        # 测试HasAttr
        has_attr = node.has_attr("test_attr")
        assert has_attr is True

    def test_has_attr_invalid(self, node):
        with pytest.raises(TypeError, match="attr_name must be a string"):
            node.has_attr(True)

    def test_has_attr_quiet(self, node):
        node.set_attr("test_attr", "test_value")
        assert node._has_attr_quiet("test_attr") is True
        assert node._has_attr_quiet("missing_attr") is False

    def test_has_attr_quiet_invalid(self, node):
        with pytest.raises(TypeError, match="attr_name must be a string"):
            node._has_attr_quiet(True)
