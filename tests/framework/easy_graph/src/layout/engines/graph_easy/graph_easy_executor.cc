/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "easy_graph/layout/engines/graph_easy/graph_easy_executor.h"
#include "easy_graph/layout/engines/graph_easy/graph_easy_visitor.h"
#include "easy_graph/layout/engines/graph_easy/graph_easy_option.h"
#include "layout/engines/graph_easy/utils/shell_executor.h"
#include "easy_graph/layout/layout_option.h"
#include "easy_graph/graph/graph.h"
#include "easy_graph/infra/log.h"
#include <cstdlib>

EG_NS_BEGIN

namespace {
// CI 镜像里默认没有安装 graph-easy。未安装时下面的 shell 调用必然失败，只会在日志里留下一条报错；
// 进程内只检查一次，未安装时直接跳过，避免每次把测试图转换成 GE 图时都启动一次 shell。
bool IsGraphEasyAvailable() {
  return std::system("command -v graph-easy > /dev/null 2>&1") == 0;
}

const GraphEasyOption *GraphEasyOptionCast(const LayoutOption *opts) {
  if (!opts) return &(GraphEasyOption::GetDefault());
  auto options = dynamic_cast<const GraphEasyOption *>(opts);
  if (options) return options;
  return &(GraphEasyOption::GetDefault());
}
}  // namespace

Status GraphEasyExecutor::Layout(const Graph &graph, const LayoutOption *opts) {
  static const bool graph_easy_available = IsGraphEasyAvailable();
  static bool skip_reported = false;
  if (!graph_easy_available) {
    if (!skip_reported) {
      skip_reported = true;
      EG_WARN("graph-easy is not installed, skip graph layout");
    }
    return EG_FAILURE;
  }
  auto options = GraphEasyOptionCast(opts);
  GraphEasyVisitor visitor(*options);
  graph.Accept(visitor);

  std::string script =
      std::string("echo \"") + visitor.GetLayout() + "\" | graph-easy " + options->GetLayoutCmdArgs(graph.GetName());
  return ShellExecutor::execute(script);
}

EG_NS_END
