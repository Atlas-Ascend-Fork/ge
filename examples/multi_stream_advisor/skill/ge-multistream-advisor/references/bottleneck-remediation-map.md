# GE 并发瓶颈 → 改写 / 控核 / GE 落地措施映射表

读取 `report.json` 中 `graphs[*].bottlenecks` 后，按 `category` 向用户给出直接针对**多流并发与 GE 图执行**的落地建议（仅在环境存在配套改造需求时再转人工改代码，本表自包含、不依赖外部仓文档）：

| `category` | 核心含义 | GE 配置 / 编译侧措施 | 图 / 算子 / 脚本侧改造措施 |
| --- | --- | --- | --- |
| `DEPENDENCY_CHOKE_POINT` | **高杠杆可改写依赖/搬运卡点**（早聚合 `Concat`/`Stack`/`AddN` 或关键路径 `TransData`/`Cast`） | 针对格式卡点核查 `precision_mode` 与 format 传播；汇报 `evidence.choke_points` 中的**反事实关键路径缩短量与理论并发上限跃升** | 将 `Linear(Concat(dense, sparse))` 等价拆为 `Linear_d(dense) + Linear_s(sparse)` 解除慢分支阻塞；统一模块 dtype/ND 布局消除关键路径转换 |
| `CORE_PINNING_OPPORTUNITY` | **同引擎并行核抢占（可控核解阻塞）**（仅在非访存瓶颈 `high_mte2 < 50%` 时触发） | 按 `evidence.core_pinning_plans` 给出的配额，通过 `_op_aicore_num` / `_op_vectorcore_num`（如 TorchAir `torchair.scope.limit_core_num`）或流级控核（`aclrtSetStreamAttribute`）实施**对称均分**或**主辅非对称预留**；**建议 AIC 与 AIV 协同控核**，并注意极小图需真机实测确认，避免减核拉长单算子抵消收益 | 将并行分支分别绑定至限核作用域/Stream（如 `limit_core_num` 配合多流），避免重算子占满全核阻塞并发分支 |
| `CONTROL_DEP_OR_SERIAL_LOCK` | 伪控制边或过宽 `_stream_label` 锁死可并行分支 | 核查 `evidence.sample_control_edges` 与 `stream_label_groups`，解除非状态/非通信保序的保守控制边，拆分过宽 `_stream_label` | 避免把无依赖分支放进同一个串行作用域或显式同步块 |
| `CORE_OR_BANDWIDTH_CONTENTION` | 核资源高占用或高 MTE2（访存受限 / 计算访存双满载 + L2 驱逐风险） | **严格区分三类**（结合 `evidence.top_mte2_ops` 的 `mte2_ratio`/`compute_ratio`/`pipe_profile` 与仿真 `l2_thrashing_risk`）：① 仅核饱和（`high_mte2 < 50%`）→ 试 `cv` 异构互补、加权合流或控核；② **高 MTE2 主导（`>= 50%`，细分 `memory_bound` 访存受限与 `dual_saturated` 计算访存双满载）→ 明确提示不建议多流与控核**（并发易触发 **L2 Cache 驱逐**与访存通路/核争抢；未采硬件计数器前严禁臆断“抢 HBM”），先做融合降读写 | **优先优化项**：先做算子融合（将中间张量锁在片上 L1/UB 消费，消减搬运与小算子）；融合后对剩余高 MTE2 权重算子再评估权重 NZ/预取或量化 |
| `CRITICAL_PATH_HEAVY_OP` | 关键路径重算子封顶多流上限（Amdahl 瓶颈） | 核查 `evidence.top_ops` 重算子 shape 对齐与最优算子实现；若核未占满且存在异构分支，试 `cv` 或 `LoadBalance:N+prof` | 优先融合重算子及其前后轻算子，或拆分单点重分支以降低关键路径占比 |
| `TINY_OP_FRAGMENTATION` | 连续 `<10us` 小算子碎片链（占比 `>= 5%`） | 开启 GE Autofuse / SuperKernel 合并连续小算子链（重点盯 `evidence.top_tiny_op_types` 与 `top_chains`），降低发射开销与中间张量反复读写 | PyTorch 侧将连续 Norm/Act/Add/Cast 替换为 `torch_npu` 融合算子；ONNX/C++ 侧在导出或图优化阶段开启算子融合 Pass |
| `REDUNDANT_DATA_MOVEMENT` | 搬运与格式/精度转换算子占比偏高 | 结合 `evidence.by_op_type_us` 与 `top_ops` 前后继精准施策：`TransData`/`Cast` 偏高时核查 `precision_mode`、ND/NZ format 传播与相关融合 Pass；多流下 `TensorMove`/`MemSet` 暴涨则减小流数 | 结合热点算子前后继排查 `Transpose`/`BroadcastTo` 来源，评估子图融合、广播共享，并统一模块间 dtype 与 layout |
| `HCCL_CRITICAL_PATH_BLOCK` | HCCL 集合通信位于关键路径并阻塞计算 | 开启多流实现通算掩盖；评估开启 MC2（MatMul + Collective）通算融合 | 评估 micro-batch 流水或异步通信前移 |
| `OP_JITTER_OR_HOST_BUBBLE` | 任务调度/同步等待空洞（Bubble 占比过高） | 多流无法掩盖调度空泡；优先确认静态图整图下沉、减少 Graph Break 或开启 Autofuse / SuperKernel 降低任务启动开销 | 移除多余同步点（`.item()`/`.cpu()`/显式 `synchronize`）并合并碎算子 |

> **动态 Shape 图边界说明**：动态图（`is_dynamic=True`）自动跳过静态多流主线；若业务输入仅在有限几个 shape 档位波动，建议先做静态分档编译以解锁静态自动多流。

## 汇报优先级建议

1. 优先汇报 `severity == "high"` 与 `DEPENDENCY_CHOKE_POINT` / `CORE_PINNING_OPPORTUNITY` 等高杠杆项（Top 3~5 条，不铺屏）。
2. 若自动多流**已拿到明显实测收益**，先给可直接落地的配置参数，再把瓶颈建议作为“二期继续挖潜项”；若**无收益或收益不及预期**，将无收益归因与解阻塞改写/控核建议作为核心结论置顶。
3. 每条建议均需带具体数字证据：**算子名 + 耗时/占比（或反事实提速幅度）→ 零改代码 GE 措施 → 可选图/脚本改写措施**。
