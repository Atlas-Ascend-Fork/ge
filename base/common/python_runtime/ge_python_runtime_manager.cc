/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/python_runtime/ge_python_runtime_manager.h"
#include "common/python_runtime/ge_python_runtime_manager_helper.h"

#include <string>

#include "framework/common/debug/ge_log.h"
#include "graph/utils/file_utils.h"

namespace ge {

PythonCApi g_python_api;

namespace {
// 用运行中解释器自己的 sysconfig 求值：附着到哪套安装就补哪套的目录，不依赖 PATH 上探测到的 python3。
// DESTSHARED 即 lib-dynload；嵌入/附着场景下宿主可能裁剪了 sys.path（缺 lib-dynload），
// 使标准库 C 扩展（如 _contextvars）在 import 时 ModuleNotFoundError，进而阻断 custom op bridge 导入。
// 只追加、不插入，不改变既有 import 优先级；目录不存在或已在 sys.path 上时不做任何事。
constexpr const char *kEnsurePythonSysPathScript = R"PY(
import os, sys, sysconfig
_candidates = []
_dest_shared = sysconfig.get_config_var('DESTSHARED')
if _dest_shared:
    _candidates.append(_dest_shared)
try:
    _platstdlib = sysconfig.get_path('platstdlib')
except Exception:
    _platstdlib = None
if _platstdlib:
    _candidates.append(os.path.join(_platstdlib, 'lib-dynload'))
for _key in ('purelib', 'platlib'):
    try:
        _candidates.append(sysconfig.get_path(_key))
    except Exception:
        pass
for _path in _candidates:
    if _path and os.path.isdir(_path) and _path not in sys.path:
        sys.path.append(_path)
)PY";
}  // namespace

GePythonRuntimeManager &GePythonRuntimeManager::Instance() {
  static GePythonRuntimeManager instance;
  return instance;
}

void GePythonRuntimeManager::AttachExistingLocked() {
  manager_is_owner_ = false;
  const char *version = g_python_api.py_get_version();
  GELOGI("[GePythonRuntime] Attach existing interpreter, version[%s], owner=0.", version);
}

Status GePythonRuntimeManager::EnsureReadyLocked() {
  if (ready_) {
    return SUCCESS;
  }
  if (!ResolvePythonCApi(nullptr, false)) {
    if (!EnsureLibpythonLoaded(&libpython_handle_)) {
      GELOGW("[GePythonRuntime] Load libpython failed.");
      return FAILED;
    }
    if (!ResolvePythonCApi(libpython_handle_, true)) {
      GELOGW("[GePythonRuntime] Resolve Python C API failed after loading libpython.");
      ResetStateLocked();
      return FAILED;
    }
  }

  if (g_python_api.py_is_initialized() != 0) {
    AttachExistingLocked();
    PatchPythonSysPathLocked();
    ready_ = true;
    return SUCCESS;
  }

  g_python_api.py_initialize();
  if (g_python_api.py_eval_threads_initialized() == 0) {
    g_python_api.py_eval_init_threads();
  }
  PatchPythonSysPathLocked();
  ReleaseInitThreadGilLocked();
  manager_is_owner_ = true;
  ready_ = true;
  const char *version = g_python_api.py_get_version();
  GELOGI("[GePythonRuntime] Initialize owned interpreter, version[%s].", version);
  return SUCCESS;
}

Status GePythonRuntimeManager::EnsureReady() {
  std::lock_guard<std::mutex> lock(mutex_);
  return EnsureReadyLocked();
}

void GePythonRuntimeManager::SetInterpreterFinalizer(void (*finalizer)()) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (manager_is_owner_) {
    interpreter_finalizer_ = finalizer;
  }
}

void GePythonRuntimeManager::PatchPythonSysPathLocked() {
  // attach 分支不保证调用线程持有 GIL，owned 分支在 Py_Initialize 后当前线程持有 GIL；
  // PyGILState_Ensure/Release 两种情况下都安全。
  const int gil_state = g_python_api.py_gil_state_ensure();
  const int run_ret = g_python_api.py_run_simple_string(kEnsurePythonSysPathScript);
  g_python_api.py_gil_state_release(gil_state);
  if (run_ret != 0) {
    GELOGW("[GePythonRuntime] Ensure python sys.path failed, attached/initialized interpreter may be incomplete.");
    return;
  }
  GELOGI("[GePythonRuntime] Ensured python sys.path contains lib-dynload and site directories.");
}

void GePythonRuntimeManager::ReleaseInitThreadGilLocked() {
  if (g_python_api.py_gil_state_check() != 0) {
    py_thread_state_ = g_python_api.py_eval_save_thread();
    GELOGI("[GePythonRuntime] Saved init thread state and released GIL.");
  }
}

void GePythonRuntimeManager::ResetStateLocked() {
  if (libpython_handle_ != nullptr) {
    // GE 初始化/反初始化是进程级的，因此这里不主动 dlclose，直到进程退出时系统统一回收
    libpython_handle_ = nullptr;
  }
  ResetPythonCApi();
  py_thread_state_ = nullptr;
  ready_ = false;
  manager_is_owner_ = false;
  interpreter_finalizer_ = nullptr;
}

Status GePythonRuntimeManager::FinalizeOwnedInterpreterLocked() {
  if (!manager_is_owner_) {
    GELOGI("[GePythonRuntime] Skip finalize because manager is not interpreter owner.");
    ResetStateLocked();
    return SUCCESS;
  }
  if (g_python_api.py_is_initialized() == 0) {
    GELOGI("[GePythonRuntime] Skip finalize because interpreter is not initialized.");
    ResetStateLocked();
    return SUCCESS;
  }
  if (py_thread_state_ != nullptr) {
    g_python_api.py_eval_restore_thread(py_thread_state_);
    py_thread_state_ = nullptr;
    GELOGI("[GePythonRuntime] Restored init thread state before finalize.");
  }
  if (interpreter_finalizer_ != nullptr) {
    interpreter_finalizer_();
  } else {
    g_python_api.py_finalize();
  }
  ResetStateLocked();
  GELOGI("[GePythonRuntime] Finalize owned interpreter done.");
  return SUCCESS;
}

Status GePythonRuntimeManager::ShutdownProcess() {
  std::lock_guard<std::mutex> lock(mutex_);
  return FinalizeOwnedInterpreterLocked();
}

}  // namespace ge
