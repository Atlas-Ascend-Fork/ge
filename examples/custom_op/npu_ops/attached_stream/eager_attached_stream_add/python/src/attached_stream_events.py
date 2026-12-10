#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
"""辅流同步 event 的创建和会话结束后的清理。"""

from contextlib import ExitStack, contextmanager

import acl

# 与 GE 模型 event 相同的 flag：
#   ACL_EVENT_SYNC | ACL_EVENT_CAPTURE_STREAM_PROGRESS | ACL_EVENT_TIME_LINE
# pyACL 不导出这些宏，按 acl_rt.h 中的数值拼接。
_EVENT_FLAGS = 0x00000001 | 0x00000002 | 0x00000008

_sync_events = ExitStack()


def check_acl(ret: int, action: str) -> None:
    if ret != 0:
        raise RuntimeError("{} failed, aclError {}".format(action, ret))


@contextmanager
def _sync_event(name: str):
    event, ret = acl.rt.create_event_with_flag(_EVENT_FLAGS)
    check_acl(ret, "acl.rt.create_event_with_flag({})".format(name))
    try:
        yield event
    finally:
        check_acl(acl.rt.destroy_event(event), "acl.rt.destroy_event({})".format(name))


def create_sync_events():
    with ExitStack() as events:
        ev_in = events.enter_context(_sync_event("ev_in"))
        ev_out = events.enter_context(_sync_event("ev_out"))
        # 已下沉的任务需要在图的整个生命周期内使用这对 event。
        _sync_events.enter_context(events.pop_all())
    return ev_in, ev_out


def release_sync_events() -> None:
    """由样例驱动在卸载图、关闭会话后调用。"""
    _sync_events.close()
