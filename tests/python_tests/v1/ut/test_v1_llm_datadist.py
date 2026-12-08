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

import ctypes
import json
import os
import unittest
from unittest.mock import patch

from llm_datadist_v1 import (
    LLMClusterInfo,
    LLMConfig,
    LLMDataDist,
    LLMException,
    LLMRole,
    LLMStatusCode,
    llm_wrapper,
)
from llm_datadist_v1.data_type import get_python_dtype_from_wrapper_dtype
from llm_datadist_v1.llm_types import CacheKeyByIdAndIndex, TransferWithCacheKeyConfig
from llm_datadist_v1.llm_utils import layer_range_to_tensor_indices
from llm_datadist_v1.llm_datadist import _shutdown_handler

_INVALID_ID = 2**64 - 1

_TEST_BASE_DIR = "../tests/dflow/llm_datadist/st/testcase/llm_datadist"
_REQUIRE_LLT_STUB_REASON = (
    "Requires GE LLT stub llm_wrapper.so; run via "
    "'bash tests/run_test.sh --ut=python' or 'bash tests/run_test.sh --st=python'."
)


def _is_llt_stub_wrapper() -> bool:
    wrapper_path = getattr(llm_wrapper, "__file__", None)
    if not wrapper_path:
        return False
    try:
        return hasattr(ctypes.CDLL(wrapper_path), "GeLlmDatadistIsLltStub")
    except OSError:
        return False


class LlmEngineV2Ut(unittest.TestCase):
    def setUp(self) -> None:
        os.environ["ASCEND_GLOBAL_LOG_LEVEL"] = "1"
        print("Begin ", self._testMethodName)

    def tearDown(self) -> None:
        os.environ.pop("RESOURCE_CONFIG_PATH", None)
        _shutdown_handler()
        print("End ", self._testMethodName)

    def _require_llt_stub(self) -> None:
        if not _is_llt_stub_wrapper():
            self.skipTest(_REQUIRE_LLT_STUB_REASON)

    @staticmethod
    def _engine_options(
        is_prompt: bool, cluster_id: int = 0, rank_id: int = -1, resource_path: str = ""
    ):
        cluster_info = {
            "cluster_id": cluster_id,
            "logic_device_id": ["0:0:0:0", "0:0:1:0", "0:0:2:0", "0:0:3:0"],
        }
        if is_prompt:
            cluster_info["listen_ip_info"] = [
                {"ip": 0, "port": 26000},
                {"ip": 1, "port": 26000},
                {"ip": 2, "port": 26000},
                {"ip": 3, "port": 26000},
            ]
        engine_options = {"llm.ClusterInfo": json.dumps(cluster_info)}
        if rank_id != -1:
            engine_options["ge.exec.rankId"] = str(rank_id)
        if resource_path != "":
            engine_options["ge.resourceConfigPath"] = resource_path
        return engine_options

    def test_simple_option(self):
        self._require_llt_stub()
        cluster_id = 0
        prompt_engine = LLMDataDist(LLMRole.PROMPT, cluster_id)
        llm_config = LLMConfig()
        llm_config.device_id = 1
        llm_config.listen_ip_info = "127.0.0.1:26000"
        llm_config.deploy_res_path = "./"
        llm_config.ge_options = {"ge.flowGraphMemMaxSize": "10000000"}
        engine_options = llm_config.generate_options()
        print("engine_options:", engine_options)
        prompt_engine.init(engine_options)

    def test_check_flow_graph_mem_max_size(self):
        cluster_id = 0
        llm_engine = LLMDataDist(LLMRole.PROMPT, cluster_id)
        llm_config = LLMConfig()
        llm_config.device_id = 0
        llm_config.listen_ip_info = "0.0.0.0:26000"
        llm_config.ge_options = {"ge.flowGraphMemMaxSize": "-1"}
        init_options = llm_config.generate_options()

        has_err = False
        try:
            llm_engine.init(init_options)
        except LLMException:
            has_err = True
        self.assertEqual(has_err, True)

    def test_check_flow_graph_mem_max_size2(self):
        self._require_llt_stub()
        cluster_id = 0
        llm_engine = LLMDataDist(LLMRole.PROMPT, cluster_id)
        llm_config = LLMConfig()
        llm_config.device_id = 0
        llm_config.listen_ip_info = "0.0.0.0:26000"
        llm_config.ge_options = {"llm.EnableCacheManager": "0"}
        init_options = llm_config.generate_options()
        has_err = False
        try:
            llm_engine.init(init_options)
        except LLMException:
            has_err = True
        self.assertEqual(has_err, False)

    def test_get_python_dtype_invalid(self):
        with self.assertRaises(ValueError):
            get_python_dtype_from_wrapper_dtype(-1)
        with self.assertRaises(ValueError):
            get_python_dtype_from_wrapper_dtype(999)

    def test_cluster_config_not_init(self):
        engine = LLMDataDist(LLMRole.PROMPT, 0)
        with self.assertRaises(LLMException):
            engine._cluster_config()

    def test_check_link_status(self):
        self._require_llt_stub()
        cluster_id = 0
        llm_engine = LLMDataDist(LLMRole.DECODER, cluster_id)
        cluster_info = {"cluster_id": 1, "logic_device_id": ["0:0:0:0"]}
        engine_options = {"llm.ClusterInfo": json.dumps(cluster_info)}
        llm_engine.init(engine_options)

        cluster = LLMClusterInfo()
        cluster.remote_cluster_id = 1
        cluster.append_local_ip_info(1, 26000)
        cluster.append_remote_ip_info(1, 26000)
        ret, rets = llm_engine.link_clusters([cluster], 5000)
        self.assertEqual(ret, LLMStatusCode.LLM_SUCCESS)
        ret, rets = llm_engine.unlink_clusters([cluster], 5000)
        self.assertEqual(ret, LLMStatusCode.LLM_SUCCESS)
        llm_engine.check_link_status(1)

    def test_switch_role_failed_option_not_set(self):
        self._require_llt_stub()
        engine = LLMDataDist(LLMRole.MIX, 0)
        options = {"ge.exec.deviceId": "0"}
        engine.init(options)
        with self.assertRaises(LLMException) as context:
            engine.switch_role(LLMRole.DECODER)
        self.assertEqual(
            context.exception.status_code, LLMStatusCode.LLM_FEATURE_NOT_ENABLED
        )

    def test_layer_range_to_tensor_indices_rejects_huge_range(self):
        with self.assertRaises(LLMException):
            layer_range_to_tensor_indices(
                range(0, 100000), range(0, 1), tensor_num_per_layer=2
            )
        with self.assertRaises(LLMException):
            layer_range_to_tensor_indices(range(0, 2**31), None)
        with self.assertRaises(LLMException):
            layer_range_to_tensor_indices(range(0, 2**63), None)
        with self.assertRaises(LLMException):
            layer_range_to_tensor_indices(
                range(0, 40000), range(0, 1), tensor_num_per_layer=2
            )
        src_indices, dst_indices = layer_range_to_tensor_indices(range(0, 1), None)
        self.assertEqual(src_indices, [0, 1])
        self.assertEqual(dst_indices, [])

    def test_transfer_with_cache_key_config_range_length(self):
        cache_key = CacheKeyByIdAndIndex(0, 1, 0)
        with self.assertRaises(LLMException):
            TransferWithCacheKeyConfig(
                cache_key, range(0, 2), range(0, 3), src_batch_index=0
            )

    def test_require_llt_stub_skips_without_stub_marker(self):
        class _DummyWrapperWithFile:
            __file__ = "/fake/llm_wrapper.so"

        class _DummyWrapperNoFile:
            pass

        class _FakeStubLib:
            GeLlmDatadistIsLltStub = object()

        class _FakeProdLib:
            pass

        with (
            patch(__name__ + ".llm_wrapper", _DummyWrapperWithFile()),
            patch(__name__ + ".ctypes.CDLL", return_value=_FakeStubLib()),
        ):
            self.assertTrue(_is_llt_stub_wrapper())
            self._require_llt_stub()

        with (
            patch(__name__ + ".llm_wrapper", _DummyWrapperWithFile()),
            patch(__name__ + ".ctypes.CDLL", return_value=_FakeProdLib()),
        ):
            self.assertFalse(_is_llt_stub_wrapper())
            with self.assertRaises(unittest.SkipTest):
                self._require_llt_stub()

        with patch(__name__ + ".llm_wrapper", _DummyWrapperNoFile()):
            self.assertFalse(_is_llt_stub_wrapper())
            with self.assertRaises(unittest.SkipTest):
                self._require_llt_stub()
