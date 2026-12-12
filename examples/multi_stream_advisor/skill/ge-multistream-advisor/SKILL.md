---
name: ge-multistream-advisor
description: GE 图多流离线分析、非暴力自动寻优（达标即停）、无收益归因与并发瓶颈/控核改写建议技能。用户装好本 Skill 后一句话即可使能：自动完成 CLI 定位、依赖自检、按需自动编装并清理临时寻优 Pass，仅需 1 次 Baseline 采集（ge_proto 图 + msprof op_summary.csv）即可分析脚本内全部静态/动态 GE 图：1) 静态图在 GE 自动多流原生空间（default / cv / LoadBalance:N / MainStream:N / 加权负载均衡）做块共享、访存争抢与 L2 驱逐风险仿真，分层多样性输出 Top-K，支持 --verify 达标即停（默认 80%）轻量上板择优；2) 事前/事后无收益实锤归因（真实 overlap_pct、副流占比、单算子膨胀率）；3) 扫描 11 类性能与并发阻塞瓶颈，直接输出算子级热点定位（按算子类型拆解、Top 热点算子前后继、访存密集 Top 算子、连续 <10us 小算子链）、依赖卡点反事实改写与同引擎控核配额建议。触发场景：GE 自动多流选型、非暴力多流寻优、排查多流无收益或劣化原因、分析 GE 图性能瓶颈与控核/融合/改写建议、ge-ms-advisor。
---

# GE 多流分析与并发诊断技能（ge-multistream-advisor）

本技能封装 `examples/multi_stream_advisor` 下的 `ge-ms-advisor` CLI 工具，面向昇腾 GE 静态图提供**零改模型代码的自动多流寻优**与**算子级性能瓶颈诊断**。**用户安装本 Skill 后只需说一句话即可触发完整闭环**，由 Agent 自动处理环境自检、按需编译并清理临时调测 Pass、执行 CLI 确定性计算与语义解读：

- **CLI 负责确定性计算**：1 次 Baseline 采集（`DUMP_GE_GRAPH=2` + `ge_proto` + `msprof`）、多图静/动态分类、调用 `graph-autofusion/multistream` + 块级核共享、访存争抢与 L2 驱逐风险仿真、分层多样性 Top-K 与达标即停验证（Early-Stop）、7+7 无收益归因与 11 类瓶颈算子级扫描。
- **Agent 负责自动引导与闭环解读**：自动定位 CLI / 检查环境 / 按需编装并清理临时 Pass、解读 `report.json` / `report.md` 中的寻优结论、早停阈值、无收益归因与算子级热点证据，给出可直接落地的配置或改造方案。

**严禁手工解析大 `ge_proto_*.txt`、手工计算 `overlap_pct` 或手写仿真脚本替代 CLI。**

---

## 一句话使能：用户意图自动路由

收到用户的自然语言请求后，按以下规则自动选择模式（**缺执行命令或文件路径时只追问这一个信息，不让用户手填技术参数**）：

| 用户一句话意图示例 | Agent 自动选择的 CLI 模式 | 是否需要临时 Pass |
| --- | --- | --- |
| “帮我分析下 `<推理命令>` 适不适合开多流 / 有哪些性能瓶颈” | **场景 1**：`run`（1 次基线采集 + 离线仿真与瓶颈诊断，默认不上板） | 否（零侵入） |
| “帮我给 `<推理命令>` 找最优多流配置 / 上板测一下多流收益” | **场景 2**：`run --verify --verify-top-k 3 --diagnose-mismatch`（分层 Top-3 + 80% 达标即停 + 偏差复采） | 是（按需编装，仅清理本次新建 Pass） |
| “我已经有 dump 图和 `op_summary.csv`，帮我离线分析一下” | **场景 3**：`analyze`（秒级纯离线分析） | 否 |
| “开了多流没提速 / 变慢了，帮我查下原因”（有单流+多流 CSV） | **场景 4**：`diagnose-mismatch`（事后实锤真因） | 否 |
| “按建议加了融合 Pass / 改了图，帮我复测看看提速多少、还要不要开多流” | **场景 5**：先跑 `run` 核验融合生效与 0 轮拦截，再按需加 `--verify --extra-configs cv` 实证复测并对比前后耗时/算子数变化 | 是（仅 `--verify` 时按需编装，仅清理本次新建 Pass） |

---

## 能力边界与分工

- **本技能主航道（GE 自动多流 + 算子级瓶颈诊断）**：
  - **自动寻优**：限 **静态 Shape** GE 图，配置空间限定在 GE 原生自动多流（`default`、`cv`、`LoadBalance:N`、`MainStream:N`、`LoadBalance:N+prof`）；动态 Shape 图在入口自动排除主线，提示“如需静态多流请先分档静态化”，仍完整输出支线瓶颈报告。
  - **无收益归因与瓶颈诊断**：覆盖全图，直接输出算子级热点定位（`by_op_type_us`、`top_ops` 前后继、`top_mte2_ops`、`top_tiny_op_types`、`choke_points`、`core_pinning_plans`）及针对性 GE / 模型算子优化建议。
  - **默认不上板**：用户未明确要求上板实测时仅运行离线分析；要求实测择优时再启用 `--verify`。
- **与手工代码改造多流的边界**：
  - 评估 GE 自动多流开关、排查自动多流无收益/假并行、扫描控核/融合/搬运/依赖卡点 → **优先走本技能 CLI**；
  - 仅当本技能识别出必须**修改模型源码**（如拆分过早 `Concat`、显式绑定限核 Stream 或替换为融合算子）时，再按建议转代码改造。
- **无 Profiling（`--no-msprof` / 仅 `ge_proto`）降级边界**：
  - 纯图模式可完成静/动态分类、纯串行拦截、伪控制边识别与流数剪枝，但**无法识别核饱和、访存瓶颈（Memory-Bound）、`<10us` 小算子开销与控核配额**（置信度 `low`），落地前必须配 `--verify` 上板兜底。

---

## Agent 自动执行工作流

### Step 0：自动环境引导（用户零手工配置）

1. **自动定位 CLI 入口（支持软链与复制安装）**：
   - 先检测 `command -v ge-ms-advisor`；
   - 若未安装，**先对本 `SKILL.md` 路径做符号链接真实路径解析**（`SKILL_REAL="$(readlink -f "<skill_md_path>")"`，不可直接对软链目录执行 `cd ../..`），再反推工具根目录 `ADVISOR_DIR="$(cd "$(dirname "$SKILL_REAL")/../.." && pwd)"` 并校验 `$ADVISOR_DIR/ge_ms_advisor/cli.py` 是否存在；
   - 若本 Skill 是**复制安装**（不含同级源码目录）且 `ge-ms-advisor` 未在 `PATH` 中，优先查找用户工作区或显式环境变量 `GE_MS_ADVISOR_DIR` 下的 `examples/multi_stream_advisor`（若仍未找到则提示用户执行 `pip install -e <ge_repo>/examples/multi_stream_advisor --no-build-isolation --no-deps`），找到后使用 `PYTHONPATH="$ADVISOR_DIR" python3 -m ge_ms_advisor.cli` 运行。
2. **依赖与脚本自检（执行分析或运行单测前先检查）**：
   - 确认 CANN 环境已加载（先 `source "$ASCEND_HOME_PATH/set_env.sh"`，确保 `msprof` 与 `$ASCEND_HOME_PATH/python/site-packages/multistream` 可用；若无 `msprof` 则提示将降级为 `--no-msprof` 纯拓扑模式）；
   - 确认 `python3 -c "import multistream"` 可导入（CLI 也会自动探测 `$ASCEND_HOME_PATH/python/site-packages` 与同级 `graph-autofusion`；若安装路径非标准，显式设置 `MULTISTREAM_PKG_PATH`）；
   - 确认用户命令每次运行都会重新触发 GE 编图（不能直接复用旧 `.om` 缓存），否则提醒清除缓存或改用在线编译入口。
3. **仅开启 `--verify` 时自动处理临时寻优 Pass（严格归属跟踪，禁止误删已有共享 Pass）**：
   - 目标路径为 `PASS_FILE="${ASCEND_OPP_PATH:-$ASCEND_HOME_PATH/opp}/vendors/ge_ms_autotune/custom_fusion_passes/libge_ms_autotune_pass.so"`；
   - **安装前先记录文件归属**：检查 `PASS_FILE` 是否在本次运行前已存在（记录 `PASS_CREATED_BY_THIS_RUN=0/1`）；
   - 若已存在（`PASS_CREATED_BY_THIS_RUN=0`）：直接复用该预装 Pass，**验证结束后严禁删除该文件**（避免破坏其他作业依赖的共享安装）；
   - 若不存在（`PASS_CREATED_BY_THIS_RUN=1`）：从同级 `../multi_stream_autotune/custom_pass` 编译并安装到 `PASS_FILE`（`cmake -S ... -B ... -DASCEND_HOME_PATH="$ASCEND_HOME_PATH" && cmake --build ... --parallel && install -m 750 ...`）；
   - **寻优结束后（无论成败）仅当 `PASS_CREATED_BY_THIS_RUN=1` 时删除本次新创建的 `PASS_FILE`**，并在回复中明确告知用户是“已清理本次安装的临时 Pass”还是“保留了用户预装的共享 Pass”。

### Step 1：按意图调用标准 CLI 命令

*(若已 `pip install -e`，可将 `PYTHONPATH="$ADVISOR_DIR" python3 -m ge_ms_advisor.cli` 简写为 `ge-ms-advisor`。)*

- **场景 1（默认零侵入分析 + 瓶颈诊断）**：
  ```bash
  ge-ms-advisor run \
      --command "<用户执行脚本命令，含编译+执行>" \
      --output-dir ./ge_ms_advisor_output
  ```
- **场景 2（引导式轻量上板择优：分层 Top-3 + 80% 达标即停 + 偏差复采）**：
  ```bash
  ge-ms-advisor run \
      --command "<用户执行脚本命令>" \
      --verify --verify-top-k 3 --diagnose-mismatch \
      --output-dir ./ge_ms_advisor_output
  ```
  *(如需全量跑满 Top-K 加 `--no-early-stop`；仅当用户显式指定额外配置时加 `--extra-configs`。)*
- **场景 3（已有 `ge_proto` 与 Profiling CSV 的纯离线分析）**：
  ```bash
  ge-ms-advisor analyze \
      --dump-dir <dump_graphs 目录或单文件> \
      --profiling-csv <op_summary.csv 或 kernel_details.csv> \
      --output-dir ./ge_ms_advisor_output
  ```
- **场景 4（事后实锤“多流无收益 / 劣化”）**：
  ```bash
  ge-ms-advisor diagnose-mismatch \
      --config-label "<多流配置名>" \
      --baseline-prof <单流 op_summary.csv> \
      --candidate-prof <多流 op_summary.csv>
  ```

### Step 2：在对话界面直接呈现完整结论（禁止只丢报告路径）

读取 `<run_dir>/report.json` 与 `<run_dir>/report.md`，**务必直接在用户界面上完整、结构化地打印以下三大板块**（不要只输出“已生成 `report.md`，请自行查看”）；若已获明显收益则把落地配置置顶、瓶颈作二期挖潜；若无收益/回退 `default` 则把无收益归因与算子级瓶颈改造建议置顶：

1. **一、多流优化结果**：
   - 说明静态/动态图数量、Profiling 匹配率（`< 50%` 时标注置信度受限）；
   - 给出可直接复制的 GE 配置（`ge.autoMultistreamParallelMode`；含 `+prof` 时附 `MINIDAG_PROFILING_PATH=<run_dir>/analysis/op_profile_clean.csv`）；
   - 开启 `--verify` 时展示实测胜出配置、加速比、增益兑现率、早停省下轮数或自动回退说明，并按 [`references/verification-deviation-guide.md`](references/verification-deviation-guide.md) 解读 `verification.early_stop_audit`。
2. **二、瓶颈分析与无收益归因（带算子级证据，严守证据边界）**：
   - 若推荐或回退 `default`，直接列出事前 `no_benefit_reasons`（含 `l2_thrashing_risk` / 并发工作集压力，以及高 `MTE2` 算子中 `访存受限` vs `计算访存双满载` 拆解）与事后 `mismatch_diagnoses[*].summary` 一句话因果结论及核心指标（`parallel_status`、`overlap_pct`、`op_duration_inflation_ratio`、同步/搬运增量）；
   - 按 [`references/bottleneck-remediation-map.md`](references/bottleneck-remediation-map.md) 在界面直接列出 `bottlenecks` Top 3~5 项的**量化占比 + 具体算子证据**（如按算子类型拆解、Top 热点算子及前后继、Top 高 `MTE2` 算子含 `MAC/VEC` 流水对照、`<10us` 小算子分布或依赖卡点反事实提速幅度）；
   - **证据边界硬约束**：默认流程仅采集 `op_summary.csv`（`PipeUtilization`）与 `ge_proto`，**未执行 `--sys-hardware-mem=on` 采集物理带宽计数器前，禁止在对话结论中写出“抢 HBM”、“HBM 带宽瓶颈”或“HBM 打满”**；解释多流无收益只基于已观测证据表述为 **L2 Cache 驱逐风险（并发工作集 > L2 容量）、MTE2 访存通路压力或核资源争抢**（且不要把 `MAC` 与 `MTE2` 双高的均衡算子一刀切称为纯访存受限）。
3. **三、可直接落地的优化指导（严格按「先融合、再判多流」排序）**：
   - 统一按 **`优先优化项`** 与 **`不建议`** 两段输出：
     - **优先优化项**：存在搬运（`TransData`/`Transpose`/`BroadcastTo`）或 `<10us` 小算子碎片时，**一律把算子融合与格式传播优化置顶**（将中间张量锁在片上 L1/UB 消费，减少中间张量读写与 L2 压力）；融合后剩余高 `MTE2` 权重算子再建议权重 NZ/预取或量化；
     - **不建议**：高 `MTE2` 算子主导且存在 L2 驱逐风险时，明确提醒**不建议开启多流与算子控核**（并发易触发 **L2 Cache 驱逐**与访存通路/核争抢）；
   - 最后附完整报告路径 `<run_dir>/report.md` 供查阅细节。

---

## 参考文档

- **并发瓶颈与改写/控核/融合落地映射表**：[`references/bottleneck-remediation-map.md`](references/bottleneck-remediation-map.md)
- **无收益归因、偏差实锤与早停阈值审视指南**：[`references/verification-deviation-guide.md`](references/verification-deviation-guide.md)
