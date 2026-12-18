/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdlib>
#include <string>
#include <gtest/gtest.h>
#include "ge/ge_api.h"
#include "ge_graph_dsl/assert/check_utils.h"
#include "ge_running_env/ge_running_env_faker.h"
#include "easy_graph/layout/graph_layout.h"
#include "easy_graph/layout/engines/graph_easy/graph_easy_executor.h"
#include "ge_running_env/dir_env.h"
#include "ge_running_env/python_host_env.h"
#include "faker/space_registry_faker.h"
#include "init_ge.h"
using namespace std;
using namespace ge;

extern "C" const char *__lsan_default_suppressions() {
  return "leak:_PyObject_Malloc\n"
         "leak:_PyObject_Realloc\n"
         "leak:PyType_GenericAlloc\n"
         "leak:PyType_Ready\n"
         "leak:PyObject_GC_New\n"
         "leak:PyObject_GC_NewVar\n"
         "leak:_PyObject_GC_Malloc\n"
         "leak:PyUnicode_New\n"
         "leak:Py_InitializeEx\n"
         "leak:PyImport_ImportModuleLevelObject\n"
         "leak:PyThread_allocate_lock\n"
         "leak:pybind11::detail::make_static_property_type\n"
         "leak:pybind11::detail::make_object_base_type\n"
         "leak:pybind11::detail::get_internals\n"
         "leak:pybind11::detail::get_local_internals\n"
         "leak:libpython\n";
}

int main(int argc, char **argv) {
  setenv("GE_PROFILING_TO_STD_OUT", "1", true);
  // Init running dir env
  DirEnv::GetInstance().InitDir();

#ifdef ST_FUSION_PASS_PY_INSTALL_DIR
  // Built-in passes are loaded by GEInitialize, before any test fixture runs.
  const char *old_python_path = std::getenv("PYTHONPATH");
  const std::string python_path = std::string(ST_FUSION_PASS_PY_INSTALL_DIR) +
                                  ((old_python_path == nullptr) ? "" : ":" + std::string(old_python_path));
  if (setenv("PYTHONPATH", python_path.c_str(), 1) != 0) {
    return 1;
  }
  test_python_host::EnsureHostPythonInitialized();
#endif

  ReInitGe();

  EG_NS::GraphEasyExecutor executor;
  EG_NS::GraphLayout::GetInstance().Config(executor, nullptr);

  GeRunningEnvFaker::BackupEnv();
  CheckUtils::init();
  gert::LoadDefaultSpaceRegistry();
  (void)gert::CreateSceneInfo();
  gert::CreateVersionInfo();
  testing::InitGoogleTest(&argc, argv);
  int ret = RUN_ALL_TESTS();
  gert::DestroyVersionInfo();
  // 用例只调用 GELib::Initialize，LoadPassPlugins 的引用计数在进程里始终不归零，
  // Python pass bridge 的进程级 shutdown 就不会执行。这样 bridge 持有的 Python
  // 模块对象会在静态单例析构时在没有 GIL 的情况下释放，进程被终止，退出码不为 0。
  // 放在所有用例执行完之后统一释放，不影响任何用例。
  (void)GEFinalize();
  // GE 清理完成后才终止宿主解释器：此时不会再有 Python 调用，Python 侧对象随之释放，
  // LeakSanitizer 在进程退出时不会把它们报成泄漏。
  test_python_host::FinalizeHostPython();
  return ret;
}
