/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef TESTS_FRAMEWORK_GE_RUNNING_ENV_INCLUDE_GE_RUNNING_ENV_PYTHON_HOST_ENV_H_
#define TESTS_FRAMEWORK_GE_RUNNING_ENV_INCLUDE_GE_RUNNING_ENV_PYTHON_HOST_ENV_H_

namespace ge {
namespace test_python_host {

// Initialize a single host-owned embedded CPython interpreter for the lifetime of a C++
// UT/ST process. GE/bridge runtimes attach to an already-initialized interpreter as non-owners,
// so repeated GEInitialize/GEFinalize or LoadPassPlugins/UnloadPassPlugins cycles across test
// cases do not restart the interpreter mid-process. When release_gil is true the main thread
// releases the GIL so worker threads may use Python; otherwise the main thread keeps holding it.
// The implementation lives in src/env/python_host_env.cc so the whole process shares one state.
void EnsureHostPythonInitialized(bool release_gil = true);

// Finalize the interpreter created by EnsureHostPythonInitialized(). Call it exactly once after
// all test cases and GE finalization have completed, when no further Python use can happen.
void FinalizeHostPython();

}  // namespace test_python_host
}  // namespace ge

#endif  // TESTS_FRAMEWORK_GE_RUNNING_ENV_INCLUDE_GE_RUNNING_ENV_PYTHON_HOST_ENV_H_
