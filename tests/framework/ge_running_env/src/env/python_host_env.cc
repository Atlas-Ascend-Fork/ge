/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "ge_running_env/python_host_env.h"

#include <dlfcn.h>
#include <cstdio>
#include <string>

namespace ge {
namespace test_python_host {
namespace {

// Set only when this helper (rather than an embedding host) created the interpreter.
struct HostPythonState {
  bool host_initialized{false};
  // Thread state detached from the main thread by PyEval_SaveThread(); restored before finalize.
  void *saved_thread_state{nullptr};
};

HostPythonState &GetHostPythonState() {
  static HostPythonState state;
  return state;
}

constexpr const char *kHostLibpythonProbeScript =
    " -c \"import os, sys, sysconfig\n"
    "version = sysconfig.get_config_var('VERSION') or ''\n"
    "lib_version = version + ('m' if sys.version_info[:2] <= (3, 7) else '') if version else ''\n"
    "libdirs = []\n"
    "for item in [os.path.join(sys.prefix, 'lib'), os.path.join(sys.exec_prefix, 'lib'), "
    "os.path.abspath(os.path.join(os.path.dirname(sys.executable), '..', 'lib')), "
    "sysconfig.get_config_var('LIBDIR') or '']:\n"
    "    if item and item not in libdirs:\n"
    "        libdirs.append(item)\n"
    "candidates = [sysconfig.get_config_var('LDLIBRARY'), sysconfig.get_config_var('INSTSONAME'), "
    "sysconfig.get_config_var('LIBRARY')]\n"
    "candidates.extend([('libpython%s.so.1.0' % lib_version) if lib_version else '', "
    "('libpython%s.so' % lib_version) if lib_version else ''])\n"
    "seen = []\n"
    "for item in candidates:\n"
    "    if item and item not in seen:\n"
    "        seen.append(item)\n"
    "for item in seen:\n"
    "    if '.so' not in item:\n"
    "        continue\n"
    "    for directory in libdirs:\n"
    "        path = os.path.join(directory, item)\n"
    "        if os.path.exists(path):\n"
    "            print(path)\n"
    "            sys.exit(0)\n"
    "for item in seen:\n"
    "    if '.so' in item:\n"
    "        print(item)\n"
    "        break\" 2>/dev/null";

std::string ResolveHostLibpythonPath(const std::string &python_command) {
  const std::string command = python_command + kHostLibpythonProbeScript;
  FILE *fp = popen(command.c_str(), "r");
  if (fp == nullptr) {
    return "";
  }
  std::string output;
  char buffer[256] = {0};
  while (fgets(buffer, sizeof(buffer), fp) != nullptr) {
    output += buffer;
  }
  const int ret = pclose(fp);
  if ((ret != 0) || output.empty()) {
    return "";
  }
  const auto newline_pos = output.find('\n');
  return (newline_pos == std::string::npos) ? output : output.substr(0U, newline_pos);
}

// Resolve a dlsym handle for the CPython C API: RTLD_DEFAULT when the symbols are already
// globally visible, otherwise a process-wide dlopen handle. Returns false when neither works.
bool ResolveHostLibpythonHandle(void *&handle) {
  // RTLD_DEFAULT (a null handle on glibc) is used when the symbols are already globally visible.
  static void *libpython_handle = nullptr;
  static bool resolved = false;
  static bool available = false;
  if (!resolved) {
    resolved = true;
    if (dlsym(RTLD_DEFAULT, "Py_Initialize") != nullptr) {
      available = true;
    } else {
      for (const std::string &candidate : {"python3", "python"}) {
        const std::string libpython_path = ResolveHostLibpythonPath(candidate);
        if (libpython_path.empty()) {
          continue;
        }
        void *opened = dlopen(libpython_path.c_str(), RTLD_NOW | RTLD_GLOBAL);
        if (opened != nullptr) {
          libpython_handle = opened;
          available = true;
          break;
        }
      }
    }
  }
  handle = libpython_handle;
  return available;
}

template <typename T>
T LookupPythonSymbol(void *handle, const char *symbol) {
  return reinterpret_cast<T>(dlsym(handle, symbol));
}

}  // namespace

void EnsureHostPythonInitialized(const bool release_gil) {
  void *handle = nullptr;
  if (!ResolveHostLibpythonHandle(handle)) {
    return;
  }
  using PyIsInitializedFn = int (*)();
  using PyInitializeFn = void (*)();
  using PyEvalThreadsInitializedFn = int (*)();
  using PyEvalInitThreadsFn = void (*)();
  using PyGILStateCheckFn = int (*)();
  using PyEvalSaveThreadFn = void *(*)();

  const auto py_is_initialized = LookupPythonSymbol<PyIsInitializedFn>(handle, "Py_IsInitialized");
  const auto py_initialize = LookupPythonSymbol<PyInitializeFn>(handle, "Py_Initialize");
  if ((py_is_initialized == nullptr) || (py_initialize == nullptr) || (py_is_initialized() != 0)) {
    return;
  }
  py_initialize();
  HostPythonState &state = GetHostPythonState();
  state.host_initialized = true;
  const auto py_eval_threads_initialized =
      LookupPythonSymbol<PyEvalThreadsInitializedFn>(handle, "PyEval_ThreadsInitialized");
  const auto py_eval_init_threads = LookupPythonSymbol<PyEvalInitThreadsFn>(handle, "PyEval_InitThreads");
  if ((py_eval_threads_initialized != nullptr) && (py_eval_init_threads != nullptr) &&
      (py_eval_threads_initialized() == 0)) {
    py_eval_init_threads();
  }
  if (release_gil) {
    const auto py_gil_state_check = LookupPythonSymbol<PyGILStateCheckFn>(handle, "PyGILState_Check");
    const auto py_eval_save_thread = LookupPythonSymbol<PyEvalSaveThreadFn>(handle, "PyEval_SaveThread");
    if ((py_gil_state_check != nullptr) && (py_eval_save_thread != nullptr) && (py_gil_state_check() != 0)) {
      state.saved_thread_state = py_eval_save_thread();
    }
  }
}

void FinalizeHostPython() {
  HostPythonState &state = GetHostPythonState();
  if (!state.host_initialized) {
    return;
  }
  void *handle = nullptr;
  if (!ResolveHostLibpythonHandle(handle)) {
    return;
  }
  using PyIsInitializedFn = int (*)();
  using PyFinalizeFn = void (*)();
  using PyEvalRestoreThreadFn = void (*)(void *);
  const auto py_is_initialized = LookupPythonSymbol<PyIsInitializedFn>(handle, "Py_IsInitialized");
  const auto py_finalize = LookupPythonSymbol<PyFinalizeFn>(handle, "Py_Finalize");
  if ((py_is_initialized == nullptr) || (py_finalize == nullptr) || (py_is_initialized() == 0)) {
    return;
  }
  if (state.saved_thread_state != nullptr) {
    const auto py_eval_restore_thread = LookupPythonSymbol<PyEvalRestoreThreadFn>(handle, "PyEval_RestoreThread");
    if (py_eval_restore_thread != nullptr) {
      py_eval_restore_thread(state.saved_thread_state);
    }
    state.saved_thread_state = nullptr;
  }
  py_finalize();
  state.host_initialized = false;
}

}  // namespace test_python_host
}  // namespace ge
