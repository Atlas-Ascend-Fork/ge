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

"""Node module for GraphEngine node operations."""

import ctypes
from typing import TYPE_CHECKING, Any, List, Optional, Tuple

from ge._capi.pygraph_wrapper import graph_lib

from ._attr import _AttrValue
from .tensor_desc import TensorDesc
from .types import AttrValueType

if TYPE_CHECKING:
    from .graph import Graph


class Node:
    """Node class for GraphEngine node operations.

    This class provides a Pythonic interface for node operations
    using the GraphEngine C API.

    Example:
        >>> # Node objects are created internally by Graph operations
        >>> nodes = graph.get_all_nodes()
        >>> for node in nodes:
        ...     name = node.name
        ...     node_type = node.type
        ...     attr = node.get_attr("some_attr")
        ...     node.set_attr("new_attr", attr_value)
    """

    def __init__(self) -> None:
        """Prevent direct instantiation of Node objects."""
        raise RuntimeError("Node objects should not be created directly.")

    def __del__(self) -> None:
        """Clean up resources."""
        if getattr(self, "_owns_handle", False):
            graph_lib.GeApiWrapper_GNode_DestroyGNode(getattr(self, "_handle", None))
            self._handle = None

    def __copy__(self) -> None:
        """Copy is not supported."""
        raise RuntimeError("Node does not support copy")

    def __deepcopy__(self, memodict) -> None:
        """Deep copy is not supported."""
        raise RuntimeError("Node does not support deepcopy")

    @property
    def name(self) -> str:
        """Get node name.

        Returns:
            Node name.

        Raises:
            RuntimeError: If name retrieval fails.
        """
        c_str = graph_lib.GeApiWrapper_GNode_GetName(self._handle)
        if not c_str:
            raise RuntimeError("Failed to get Node name")

        try:
            return ctypes.string_at(c_str).decode("utf-8")
        finally:
            graph_lib.GeApiWrapper_FreeString(c_str)

    def set_name(self, name: str) -> None:
        """Set node name.

        The node name must be unique within its graph; a duplicate name may break
        name-based addressing (graph copy / edge relink / dump routing).

        Args:
            name: New node name.

        Raises:
            TypeError: If name is not a string.
            RuntimeError: If renaming fails.
        """
        if not isinstance(name, str):
            raise TypeError("Node name must be a string")

        ret = graph_lib.GeApiWrapper_GNode_SetName(self._handle, name.encode("utf-8"))
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to set Node name to {name}")

    @property
    def type(self) -> str:
        """Get node type.

        Returns:
            Node type.

        Raises:
            RuntimeError: If type retrieval fails.
        """
        c_str = graph_lib.GeApiWrapper_GNode_GetType(self._handle)
        if not c_str:
            raise RuntimeError("Failed to get Node type")

        try:
            return ctypes.string_at(c_str).decode("utf-8")
        finally:
            graph_lib.GeApiWrapper_FreeString(c_str)

    @classmethod
    def _create_from(
        cls, node_handle: ctypes.c_void_p, owns_handle: bool = True
    ) -> "Node":
        """Create Node object from C++ handle.(internal use only by e.g Graph.get_all_nodes()
        or TensorHolder._get_node_snapshot(), do not use this method directly)

        Args:
            node_handle: C++ GNode object handle.
            owns_handle: Whether to own the handle.

        Returns:
            Node object.

        Raises:
            ValueError: If node_handle is None.
        """
        if not node_handle:
            raise ValueError("Node handle cannot be None")
        instance = cls.__new__(cls)
        instance._handle = node_handle
        instance._owns_handle = owns_handle
        return instance

    def get_native_identity(self) -> int:
        """Return the stable graph-engine identity for this node.

        Python ``Node`` wrappers are copied when graph edge queries cross the
        C API boundary, so the wrapper handle itself is not a reliable node
        identity.  This value is the address of the underlying graph-engine
        ``Node`` and is intended for internal graph-consistency checks.
        """
        return int(graph_lib.GeApiWrapper_GNode_GetIdentity(self._handle))

    def _has_subgraph_instances(self) -> bool:
        """Return whether the operator descriptor carries subgraph instance metadata.

        Raises:
            RuntimeError: If the subgraph instance query fails.
        """
        has_instances = ctypes.c_bool()
        ret = graph_lib.GeApiWrapper_GNode_HasSubgraphInstances(
            self._handle, ctypes.byref(has_instances)
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError("Failed to query Node subgraph instances")
        return has_instances.value

    def set_subgraph(self, subgraph_ir_name: str, subgraph: "Graph") -> None:
        """Bind an independent graph to a static slot and register it in the root graph."""
        from .graph import Graph

        name = self._encode_subgraph_ir_name(subgraph_ir_name)
        if not isinstance(subgraph, Graph):
            raise TypeError("subgraph must be a Graph")

        ret = graph_lib.GeApiWrapper_GNode_SetSubgraph(
            self._handle, name, subgraph._handle
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to bind subgraph to slot '{subgraph_ir_name}'")

    def set_subgraphs(self, subgraph_ir_name: str, subgraphs: List["Graph"]) -> None:
        """Bind independent graphs in order to a dynamic slot and register them in the root graph."""
        from .graph import Graph

        name = self._encode_subgraph_ir_name(subgraph_ir_name)
        if not isinstance(subgraphs, list) or any(
            not isinstance(graph, Graph) for graph in subgraphs
        ):
            raise TypeError("subgraphs must be a list of Graph objects")

        handles = (ctypes.c_void_p * len(subgraphs))(
            *(graph._handle for graph in subgraphs)
        )
        ret = graph_lib.GeApiWrapper_GNode_SetSubgraphs(
            self._handle, name, handles, len(handles)
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to bind subgraphs to slot '{subgraph_ir_name}'")

    @staticmethod
    def _encode_subgraph_ir_name(name: str) -> bytes:
        if not isinstance(name, str):
            raise TypeError("subgraph_ir_name must be a string")
        if not name or "\0" in name:
            raise ValueError("subgraph_ir_name must be non-empty and contain no NUL")
        return name.encode("utf-8")

    def get_in_control_nodes(self) -> List["Node"]:
        """Get input control nodes.

        Returns:
            List of input control Node objects.
        """
        node_num = ctypes.c_size_t()
        nodes = graph_lib.GeApiWrapper_GNode_GetInControlNodes(
            self._handle, ctypes.byref(node_num)
        )
        if not nodes:
            return []

        try:
            return [Node._create_from(nodes[i]) for i in range(node_num.value)]
        finally:
            graph_lib.GeApiWrapper_GNode_FreeGNodeArray(nodes)

    def get_in_data_nodes_and_port_indexes(self, in_index: int) -> Tuple["Node", int]:
        """Get input data node and port index.

        Args:
            in_index: Input index.

        Returns:
            Tuple of (input Node, port index).

        Raises:
            TypeError: If in_index is not an integer.
            RuntimeError: If retrieval fails.
        """
        if not isinstance(in_index, int):
            raise TypeError("Input index must be an integer")

        in_node = ctypes.c_void_p()
        index = ctypes.c_int32()

        ret = graph_lib.GeApiWrapper_GNode_GetInDataNodesAndPortIndexes(
            self._handle, in_index, ctypes.byref(in_node), ctypes.byref(index)
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to get input data node for index {in_index}")

        return Node._create_from(in_node), index.value

    def get_out_data_nodes_and_port_indexes(
        self, out_index: int
    ) -> List[Tuple["Node", int]]:
        """Get output data nodes and port indexes.

        Args:
            out_index: Output index.

        Returns:
            List of Tuple of (output Node, port index).

        Raises:
            TypeError: If out_index is not an integer.
            RuntimeError: If retrieval fails.
        """
        if not isinstance(out_index, int):
            raise TypeError("Output index must be an integer")
        out_nodes = ctypes.POINTER(ctypes.c_void_p)()
        out_indexes = ctypes.POINTER(ctypes.c_int32)()
        size = ctypes.c_int()
        ret = graph_lib.GeApiWrapper_GNode_GetOutDataNodesAndPortIndexes(
            self._handle,
            out_index,
            ctypes.byref(out_nodes),
            ctypes.byref(out_indexes),
            ctypes.byref(size),
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to get output data node for index {out_index}")
        try:
            return [
                (Node._create_from(out_nodes[i]), out_indexes[i])
                for i in range(size.value)
            ]
        finally:
            graph_lib.GeApiWrapper_GNode_FreeGNodeArray(out_nodes)
            graph_lib.GeApiWrapper_GNode_FreeIntArray(out_indexes)

    def get_attr(self, key: str) -> Any:
        """Get node attribute.

        Args:
            key: Attribute name.

        Returns:
            Attribute value.

        Raises:
            TypeError: If key is not a string.
            RuntimeError: If attribute retrieval fails.
        """
        if not isinstance(key, str):
            raise TypeError("Attribute key must be a string")

        attr_value = _AttrValue()
        key_bytes = key.encode("utf-8")

        ret = graph_lib.GeApiWrapper_GNode_GetAttr(self._handle, key_bytes, attr_value)
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to get attribute '{key}' from Node")

        return attr_value.get_value()

    def set_attr(
        self, key: str, value: Any, *, attr_type: Optional[AttrValueType] = None
    ) -> None:
        """Set node attribute.

        Args:
            key: Attribute name.
            value: Attribute value.
            attr_type: Explicit list type, required for an empty list.

        Raises:
            TypeError: If arguments have wrong types.
            RuntimeError: If attribute setting fails.
        """
        if not isinstance(key, str):
            raise TypeError("Attribute key must be a string")

        key_bytes = key.encode("utf-8")
        attr_value = _AttrValue()
        attr_value.set_value(value, attr_type)
        ret = graph_lib.GeApiWrapper_GNode_SetAttr(self._handle, key_bytes, attr_value)
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(f"Failed to set attribute '{key}' on Node {self.name}")

    def get_input_attr(self, attr_name: str, input_index: int) -> Any:
        """Get input attribute.

        Args:
            attr_name: Attribute name.
            input_index: Input index.

        Returns:
            Attribute value.

        Raises:
            TypeError: If arguments have wrong types.
            RuntimeError: If attribute retrieval fails.
        """
        if not isinstance(attr_name, str):
            raise TypeError("Attribute name must be a string")
        if not isinstance(input_index, int):
            raise TypeError("Input index must be an integer")

        attr_value = _AttrValue()
        attr_name_bytes = attr_name.encode("utf-8")

        ret = graph_lib.GeApiWrapper_GNode_GetInputAttr(
            self._handle,
            attr_name_bytes,
            ctypes.c_uint32(input_index),
            attr_value._av_ptr,
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(
                f"Failed to get Node {self.name} input attribute '{attr_name}' for index {input_index}"
            )

        return attr_value.get_value()

    def set_input_attr(
        self,
        attr_name: str,
        input_index: int,
        value: Any,
        *,
        attr_type: Optional[AttrValueType] = None,
    ) -> None:
        """Set input attribute.

        Args:
            attr_name: Attribute name.
            input_index: Input index.
            value: Attribute value.
            attr_type: Explicit list type, required when the element type cannot be inferred.

        Raises:
            TypeError: If arguments have wrong types.
            RuntimeError: If attribute setting fails.
        """
        if not isinstance(attr_name, str):
            raise TypeError("Attribute name must be a string")
        if not isinstance(input_index, int):
            raise TypeError("Input index must be an integer")

        attr_name_bytes = attr_name.encode("utf-8")
        attr_value = _AttrValue()
        attr_value.set_value(value, attr_type)
        ret = graph_lib.GeApiWrapper_GNode_SetInputAttr(
            self._handle,
            attr_name_bytes,
            ctypes.c_uint32(input_index),
            attr_value._av_ptr,
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(
                f"Failed to set Node {self.name} input attribute '{attr_name}' for index {input_index}"
            )

    def get_output_attr(self, attr_name: str, output_index: int) -> Any:
        """Get output attribute.

        Args:
            attr_name: Attribute name.
            output_index: Output index.

        Returns:
            Attribute value.

        Raises:
            TypeError: If arguments have wrong types.
            RuntimeError: If attribute retrieval fails.
        """
        if not isinstance(attr_name, str):
            raise TypeError("Attribute name must be a string")
        if not isinstance(output_index, int):
            raise TypeError("Output index must be an integer")

        attr_value = _AttrValue()
        attr_name_bytes = attr_name.encode("utf-8")

        ret = graph_lib.GeApiWrapper_GNode_GetOutputAttr(
            self._handle,
            attr_name_bytes,
            ctypes.c_uint32(output_index),
            attr_value._av_ptr,
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(
                f"Failed to get Node {self.name} output attribute '{attr_name}' for index {output_index}"
            )

        return attr_value.get_value()

    def set_output_attr(
        self,
        attr_name: str,
        output_index: int,
        value: Any,
        *,
        attr_type: Optional[AttrValueType] = None,
    ) -> None:
        """Set output attribute.

        Args:
            attr_name: Attribute name.
            output_index: Output index.
            value: Attribute value.
            attr_type: Explicit list type, required when the element type cannot be inferred.

        Raises:
            TypeError: If arguments have wrong types.
            RuntimeError: If attribute setting fails.
        """
        if not isinstance(attr_name, str):
            raise TypeError("Attribute name must be a string")
        if not isinstance(output_index, int):
            raise TypeError("Output index must be an integer")

        attr_name_bytes = attr_name.encode("utf-8")
        attr_value = _AttrValue()
        attr_value.set_value(value, attr_type)
        ret = graph_lib.GeApiWrapper_GNode_SetOutputAttr(
            self._handle,
            attr_name_bytes,
            ctypes.c_uint32(output_index),
            attr_value._av_ptr,
        )
        if ret != 0:  # GRAPH_SUCCESS
            raise RuntimeError(
                f"Failed to set Node {self.name} output attribute '{attr_name}' for index {output_index}"
            )

    def get_out_control_nodes(self) -> List["Node"]:
        """Get output control nodes.

        Returns:
            List of output control Node objects.
        """
        node_num = ctypes.c_size_t()
        nodes = graph_lib.GeApiWrapper_GNode_GetOutControlNodes(
            self._handle, ctypes.byref(node_num)
        )
        if not nodes:
            return []

        try:
            return [Node._create_from(nodes[i]) for i in range(node_num.value)]
        finally:
            graph_lib.GeApiWrapper_GNode_FreeGNodeArray(nodes)

    def get_inputs_size(self) -> int:
        """Get input size

        Returns:
            Number of input size
        """
        return graph_lib.GeApiWrapper_GNode_GetInputsSize(self._handle)

    def get_outputs_size(self) -> int:
        """Get output size

        Returns:
            Number of output size
        """
        return graph_lib.GeApiWrapper_GNode_GetOutputsSize(self._handle)

    def has_attr(self, attr_name: str) -> bool:
        """Has attribute

        Args:
            attr_name: Attribute name.

        Returns:
            If node has attribute of this name.
        """
        if not isinstance(attr_name, str):
            raise TypeError("attr_name must be a string")

        attr_name_bytes = attr_name.encode("utf-8")
        return graph_lib.GeApiWrapper_GNode_HasAttr(self._handle, attr_name_bytes)

    def get_input_desc(self, index: int) -> TensorDesc:
        """Get input tensor descriptor.

        Args:
            index: Input index.

        Returns:
            TensorDesc object.
        """
        if not isinstance(index, int):
            raise TypeError("Input index must be an integer")

        desc_handle = graph_lib.GeApiWrapper_GNode_GetInputDesc(
            self._handle, ctypes.c_int32(index)
        )
        if not desc_handle:
            raise RuntimeError(f"Failed to get input desc for index {index}")
        return TensorDesc._create_from(desc_handle)

    def update_input_desc(self, index: int, tensor_desc: TensorDesc) -> None:
        """Update input tensor descriptor.

        Args:
            index: Input index.
            tensor_desc: New tensor descriptor.
        """
        if not isinstance(index, int):
            raise TypeError("Input index must be an integer")
        if not isinstance(tensor_desc, TensorDesc):
            raise TypeError("tensor_desc must be a TensorDesc")

        ret = graph_lib.GeApiWrapper_GNode_UpdateInputDesc(
            self._handle, ctypes.c_int32(index), tensor_desc
        )
        if ret != 0:
            raise RuntimeError(f"Failed to update input desc for index {index}")

    def get_output_desc(self, index: int) -> TensorDesc:
        """Get output tensor descriptor.

        Args:
            index: Output index.

        Returns:
            TensorDesc object.
        """
        if not isinstance(index, int):
            raise TypeError("Output index must be an integer")

        desc_handle = graph_lib.GeApiWrapper_GNode_GetOutputDesc(
            self._handle, ctypes.c_int32(index)
        )
        if not desc_handle:
            raise RuntimeError(f"Failed to get output desc for index {index}")
        return TensorDesc._create_from(desc_handle)

    def update_output_desc(self, index: int, tensor_desc: TensorDesc) -> None:
        """Update output tensor descriptor.

        Args:
            index: Output index.
            tensor_desc: New tensor descriptor.
        """
        if not isinstance(index, int):
            raise TypeError("Output index must be an integer")
        if not isinstance(tensor_desc, TensorDesc):
            raise TypeError("tensor_desc must be a TensorDesc")

        ret = graph_lib.GeApiWrapper_GNode_UpdateOutputDesc(
            self._handle, ctypes.c_int32(index), tensor_desc
        )
        if ret != 0:
            raise RuntimeError(f"Failed to update output desc for index {index}")

    def _has_attr_quiet(self, attr_name: str) -> bool:
        """Like :meth:`has_attr`, but an absent attribute is not logged.

        ``has_attr`` goes through ``GNode::HasAttr``, which logs a warning for
        every missing attribute.  Internal callers that probe optional
        attributes on every node use this query instead.
        """
        if not isinstance(attr_name, str):
            raise TypeError("attr_name must be a string")

        attr_name_bytes = attr_name.encode("utf-8")
        return graph_lib.GeApiWrapper_GNode_HasAttrQuiet(self._handle, attr_name_bytes)
