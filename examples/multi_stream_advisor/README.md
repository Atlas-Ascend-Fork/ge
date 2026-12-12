# GE 多流分析、定向择优与瓶颈诊断工具（CLI + Skill）

[English](README_en.md)

面向昇腾 GE 静态图的**多流分析、分析引导式实测择优、无收益深度归因与并发瓶颈诊断**工具（零侵入用户脚本与 GE 主干代码），提供独立 Python CLI 与配套 Agent Skill 双形态交付。

> **核心设计理念**：多流并发受图结构、同引擎抢核、L2 Cache 驱逐与访存争抢、`<10us` 小算子粒度与跨流同步等多因素交错耦合影响，静态分析能够高可信地识别无并发空间与显性瓶颈，但难以一步自动锁死全局最优或安全自动改图/改核。因此本工具坚持 **「分析控范围 + 真机实测」** 与 **「输出高可信《瓶颈诊断报告》+ 人工/试点闭环」**，在大幅降低上板寻优成本的同时确保实测可靠与改造安全。

---

## 极速上手：装好 Skill 后一句话使能（推荐）

拿到本目录代码后，推荐将自带 Skill **软链**到你的编码 Agent 的 skills 目录（以 `~/.agents/skills/` 为例）；若选择**复制**到 Agent 目录，请先执行一次 `pip install -e examples/multi_stream_advisor --no-build-isolation --no-deps`（或设置 `GE_MS_ADVISOR_DIR`）以确保 Agent 可定位 CLI：

```bash
mkdir -p ~/.agents/skills
ln -s "$(pwd)/examples/multi_stream_advisor/skill/ge-multistream-advisor" ~/.agents/skills/ge-multistream-advisor
```

装好后无需记忆 CLI 参数或手工编装寻优 Pass，**直接对 Agent 说一句话即可**：

- **仅分析多流潜力与算子级瓶颈（零侵入、默认不上板）**：
  > “用 `ge-multistream-advisor` 分析下 `python3 infer.py` 适不适合开多流，以及图里有哪些性能瓶颈。”
- **分析剪枝 + 轻量上板择优 + 偏差实锤（Agent 自动编装并测后清理临时 Pass）**：
  > “用 `ge-multistream-advisor` 帮我给 `python3 infer.py` 上板找最优多流配置，没收益的话查明原因并给出优化建议。”
- **已有 dump 图 / `op_summary.csv` 纯离线排查**：
  > “用 `ge-multistream-advisor` 离线分析 `./dump_graphs` 和 `./op_summary.csv`，告诉我多流建议和具体瓶颈算子。”

*(若不使用 Agent，直接运行下方 Python CLI 命令同样只需 1 条命令。)*

---

## 能力边界与依赖说明

### 本工具做的事

- **零侵入单次基线采集**：直接传入用户原执行命令，自动注入 `DUMP_GE_GRAPH=2`（`ge_proto`）与 `msprof`，仅需 **1 次单流运行** 即可完成全部静态/动态图的结构与 Profiling 解析；
- **分析引导式实测择优（`run --verify`）**：针对静态 Shape 图，离线复用 `graph-autofusion/multistream` 与块级核共享 / 访存争抢 / L2 驱逐风险物理模型排序，结合 **前置 0 轮拦截（无收益直接判 `default`）+ 分层多样性 Top-3 + 80% 达标即停（Early-Stop）+ 无正收益自动回退**，严控上板试错轮数；
- **事前 + 事后无收益深度归因**：事前 7 类机理规则定位为何无并发空间；事后 `--diagnose-mismatch` 对比单流/多流 Profiling（自动过滤非模型杂项并切分稳态单步），实锤未切流、假并行、抢核膨胀、搬运/同步增量等真因；
- **高可信并发瓶颈诊断与优化指引**：扫描 11 类性能与并发阻塞关键点，重点输出**过早汇合/格式转换卡点的反事实收益估算**、**同引擎抢核控核配额建议（访存瓶颈下明确不建议控核）**与**连续 `<10us` 小算子融合链清单**，指导人工改图、去搬运、融合或控核解阻后再复测多流。

### 能力边界与跨目录依赖

- **静态 Shape 聚焦**：自动多流推荐与实测闭环聚焦 **静态 Shape** GE 图；若检测到动态 Shape（`-1/-2`），入口自动跳过静态多流主线，仅保留支线瓶颈诊断。
- **与 `../multi_stream_autotune` 的依赖关系**：
  - **纯分析 / 瓶颈诊断 / 事后偏差排查**（`run` 不加 `--verify`、`analyze`、`diagnose-mismatch`）：**100% 独立运行**，不依赖 `multi_stream_autotune`；
  - **开启 `--verify` 真机实测择优时**：默认复用同级 `../multi_stream_autotune/ge_ms_autotune.py` 驱动脚本，并需要预先编译安装其 `custom_pass/libge_ms_autotune_pass.so`（也可通过 `--autotune-script` 指定路径）；如需在单模型上做全空间暴力摸顶，可直接调用 `../multi_stream_autotune/ge_ms_autotune.py` 兜底。
- **不做的事**：不自动修改用户模型源码、不自动下发高风险改核参数、不校验各候选配置间的计算精度一致性（建议在被测脚本内自带校验）。

---

## 用户端到端使用流程

```text
[ 用户原执行命令 ]   ──▶  [ Step 1 · 一键基线采集与分析 ]       ──▶  ◆ 是否有并发空间？
 (零侵入 / 无Patch)        ge-ms-advisor run --verify                  ├── 否 → 前置 0 轮拦截，直接保持 default
                           (仅 1 次单流采集 + 排序 + 诊断)              └── 是 → Step 2 · 分层 Top-3 真机实测
                                                                                 (80% 达标即停 / 无收益自动回退)
                                                                                     ├── 达标 → 直接落地实测胜出配置
                                                                                     └── 受限 → 阅读《瓶颈诊断报告》
                                                                                                人工改图 / 去搬运 / 控核试点
                                                                                                     │
                                      ◀────────── 第二轮闭环：解阻后回流复测释放更高多流收益 ───────────┘
```

---

## 目录结构

```text
multi_stream_advisor/
├── README.md / README_en.md
├── setup.py                              可选本地安装（安装后可直接使用 ge-ms-advisor 命令）
├── ge_ms_advisor/
│   ├── cli.py                            CLI 入口：run / collect / analyze / verify / diagnose-mismatch
│   ├── collectors/                       单机采集（local_collector.py）与跨机接口预留（remote_collector.py）
│   ├── parsers/                          GE Proto 解析、msprof 稳态切分与杂项过滤、SoC 核数探测
│   ├── analysis/                         静/动态分类、DAG 指标、物理仿真、分层 Top-K、7+7 归因、瓶颈诊断
│   ├── verification/                     轻量上板验证闭环（board_verifier.py：早停 / 回退 / 偏差复采）
│   └── reporting/                        Markdown 与 JSON 报告生成
├── skill/ge-multistream-advisor/         配套 Agent Skill 及两份参考指南
│   ├── SKILL.md
│   └── references/
│       ├── bottleneck-remediation-map.md
│       └── verification-deviation-guide.md
└── tests/                                单元测试（45 个离线用例，无需 NPU 即可运行）
```

---

## 环境前置条件

### 1. 基础环境（所有模式通用）

- Python 3.7+（核心模块仅依赖标准库；离线多流切分复用 `multistream` 包，如未安装可通过 `export MULTISTREAM_PKG_PATH=/path/to/graph-autofusion` 指定路径）；
- 执行 `run` / `collect` 在线采集时，需加载昇腾 CANN 环境并确保 `msprof` 在 `PATH` 中（若无 `msprof`，可加 `--no-msprof` 降级为纯拓扑分析模式）：

```bash
source /path/to/cann/set_env.sh
export ASCEND_HOME_PATH=/path/to/cann
which msprof
```

- 被测用户脚本每次启动必须**重新触发 GE 编图**（不能跳过编译直接复用旧 `.om` 缓存），测试期间尽量独占 NPU 设备。

### 2. 仅开启 `--verify` 时：编译并安装寻优自定义 Pass

开启 `--verify` 进行真机实测择优前，需按 [../multi_stream_autotune/README.md](../multi_stream_autotune/README.md) 编译并安装自定义 Pass（用于零侵入下发多流配置与输出 STEP 耗时打点）：

```bash
cd examples/multi_stream_autotune
cmake -S custom_pass -B build -DASCEND_HOME_PATH="${ASCEND_HOME_PATH}"
cmake --build build --parallel

PASS_DIR="${ASCEND_OPP_PATH:-$ASCEND_HOME_PATH/opp}/vendors/ge_ms_autotune/custom_fusion_passes"
mkdir -p "${PASS_DIR}"
install -m 750 build/libge_ms_autotune_pass.so "${PASS_DIR}/"
```

> **重要**：寻优与验证完成后，若该 `.so` 是本次临时安装的，请务必删除以避免将调测打点带入生产环境；若为环境已有预装的共享 Pass，请勿误删：
> ```bash
> rm -f "${PASS_DIR}/libge_ms_autotune_pass.so"
> ```

### 3. 可选安装（获取 `ge-ms-advisor` 命令）

不安装可直接通过 `PYTHONPATH=examples/multi_stream_advisor python3 -m ge_ms_advisor.cli` 调用；也可在 `examples/multi_stream_advisor` 目录下以可编辑模式安装：

```bash
pip install -e examples/multi_stream_advisor --no-build-isolation --no-deps
```

---

## 快速使用（四大核心场景）

### 场景 1：一键分析 + 引导式真机实测择优（主推闭环）

先做 1 次单流 Baseline 采集与瓶颈诊断；若判定无并发空间则 **0 轮拦截直接返回 `default`**；若有潜力则按分层多样性 Top-3 顺序上板，实测兑现率 `>= 80%` 且加速 `>= 1.10x` 立即停机，无正收益自动回退 `default`：

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli run \
    --command "python3 run_model.py" \
    --verify \
    --verify-top-k 3 \
    --output-dir ./ge_ms_advisor_output
```

如需在实测不及预期时自动二次采集多流 Profiling 并实锤根因，追加 `--diagnose-mismatch`；如需跑满全部 Top-K 不提前早停，追加 `--no-early-stop`：

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli run \
    --command "python3 run_model.py" \
    --verify --verify-top-k 3 \
    --diagnose-mismatch \
    --output-dir ./ge_ms_advisor_output
```

### 场景 2：仅单次采集 + 离线分析与瓶颈诊断（默认不上板）

不依赖 `libge_ms_autotune_pass.so`，仅跑 1 次原命令即可产出多流排序预估、无收益事前归因与《瓶颈诊断报告》：

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli run \
    --command "python3 run_model.py" \
    --output-dir ./ge_ms_advisor_output
```

### 场景 3：已有 `ge_proto` 与 Profiling CSV 的纯离线分析

无需 NPU，直接基于已有导出文件离线分析：

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli analyze \
    --dump-dir ./dump_graphs \
    --profiling-csv ./op_summary.csv \
    --soc Ascend910_9362 \
    --output-dir ./ge_ms_advisor_output
```

### 场景 4：事后实锤“多流无收益 / 劣化”（`diagnose-mismatch`）

已有单流与多流两份 `msprof` 导出的 `op_summary*.csv` 时，快速量化真实多流重叠率 `overlap_pct`、算子耗时膨胀率、副流负载占比与搬运/同步增量：

```bash
PYTHONPATH=examples/multi_stream_advisor \
python3 -m ge_ms_advisor.cli diagnose-mismatch \
    --config-label LoadBalance:4 \
    --baseline-prof ./single_op_summary.csv \
    --candidate-prof ./multi_op_summary.csv
```

---

## 常用参数速查

| 参数 | 默认值 | 说明 |
|---|---|---|
| `--command` | 必填（`run`/`collect`） | 被测用户执行命令（需包含 GE 编图与推理执行） |
| `--output-dir` | `./ge_ms_advisor_output` | 输出根目录，每次运行生成独立 `run_<timestamp>/` |
| `--verify` | 关闭 | 显式开启分析引导式真机实测择优 |
| `--verify-top-k` | `3` | `--verify` 时最多验证的分层多样性候选数 |
| `--early-stop-ratio` | `0.80` | 达标即停净增益兑现率阈值：`(实测-1)/(预估-1) >= 0.80` |
| `--early-stop-min-speedup` | `1.10` | 触发早停所需的最低实测加速比 |
| `--no-early-stop` | 关闭 | 关闭早停，跑满全部 Top-K 候选 |
| `--extra-configs` | 空 | 追加指定候选一并仿真与验证（逗号分隔，如 `cv,MainStream:4,LoadBalance:4+prof`） |
| `--diagnose-mismatch` | 关闭 | `--verify` 实测不及预期时自动二次采集多流 Profiling 实锤真因 |
| `--repeat` / `--drop-first` / `--min-steps` | `3` / `1` / `5` | 透传给验证驱动的每候选重复编译次数、丢弃热身步数与最小有效步数 |
| `--autotune-script` | `../multi_stream_autotune/ge_ms_autotune.py` | 验证驱动脚本路径（可按需自定义） |
| `--no-msprof` | 关闭 | 跳过 `msprof` 采集，降级为纯图拓扑分析（此时无法诊断核/带宽瓶颈） |
| `--soc` / `--aic-cores` / `--aiv-cores` | 自动探测 | 离线模式或手工覆写目标芯片型号与 AIC/AIV 核数 |

---

## 输出产物与生产落地

每次执行会在 `--output-dir` 下生成 `run_<timestamp>/` 目录：

```text
run_<timestamp>/
├── report.md                     可读性完整报告（推荐配置、验证结果、无收益归因、瓶颈与控核建议）
├── report.json                   结构化全量结果（供 Agent Skill 或自动化流水线消费）
├── analysis/
│   └── op_profile_clean.csv      清洗后的干净算子耗时表（含 +prof 配置时直接作为 MINIDAG_PROFILING_PATH）
├── baseline/                     单流基线 ge_proto dump 与 msprof 原始采集产物
└── verify/                       开启 --verify 时的逐轮验证结果与偏差复采目录
```

### 生产环境落地方式

1. **直接落地自动多流配置**：
   - 将报告推荐的胜出配置（如 `LoadBalance:6`、`cv`）配置到 GE 编译选项 `ge.autoMultistreamParallelMode`；
   - 若胜出配置带 `+prof` 后缀（如 `LoadBalance:6+prof`），同时配置环境变量指向清洗后的 Profiling 文件：
     `export MINIDAG_PROFILING_PATH=<run_dir>/analysis/op_profile_clean.csv`。
2. **依据《瓶颈诊断报告》做二期解阻优化**：
   - **过早汇合 / 格式搬运卡点（`DEPENDENCY_CHOKE_POINT` / `REDUNDANT_DATA_MOVEMENT`）**：按报告定位的算子名拆分同步屏障或统一 dtype/layout，消除关键路径阻塞后再复测多流；
   - **同引擎抢核控核（`CORE_PINNING_OPPORTUNITY`）**：当非访存瓶颈时，按报告给出的核配额通过 `_op_aicore_num` / `_op_vectorcore_num`（如 TorchAir `torchair.scope.limit_core_num`）配合多流实施 **AIC + AIV 协同控核**，并在真机上对比实测收益（注意极小图需防减核拉长单算子抵消收益）；
   - **高 MTE2（访存受限 / 计算访存双满载 + L2 驱逐风险）或 `<10us` 小算子碎片（`BANDWIDTH_BOUND` / `TINY_OP_FRAGMENTATION`）**：**优先算子融合**（如 Attention/LayerNorm 融合、Autofuse/SuperKernel，将中间张量锁在片上 L1/UB 消费，消减搬运与中间张量读写），**不建议开启多流或控核**；融合后剩余高 MTE2 权重算子再评估权重 NZ/预取或量化。

---

## 配套 Agent Skill 与单元测试

- **配套 Agent Skill**：位于 [skill/ge-multistream-advisor/SKILL.md](skill/ge-multistream-advisor/SKILL.md)（附两份自包含参考手册），可直接挂载到编码 Agent 的 skills 目录，实现自动跑前自检、CLI 调度、报告解读、早停阈值审视与定向改写建议。
- **运行离线单元测试**（无需昇腾 NPU；需确保 CANN `set_env.sh` 已加载或 `MULTISTREAM_PKG_PATH` 指向含 `multistream/` 的目录）：

```bash
source "$ASCEND_HOME_PATH/set_env.sh"  # 或 export MULTISTREAM_PKG_PATH=<multistream父目录>
PYTHONPATH=examples/multi_stream_advisor \
python3 -m unittest discover -s examples/multi_stream_advisor/tests -v
```

---

## 常见问题排查（FAQ）

1. **提示未捕获到 `ge_proto` 图文件**：检查被测脚本是否跳过了编译直接加载已有 `.om` 缓存，或脚本内部覆盖了 `DUMP_GE_GRAPH` / `DUMP_GRAPH_PATH` 环境变量。
2. **开启 `--verify` 提示未生效或跳过验证**：确认已按前置步骤编译安装 `libge_ms_autotune_pass.so`，且 `../multi_stream_autotune/ge_ms_autotune.py` 存在（或通过 `--autotune-script` 指定）。
3. **动态 Shape 图被跳过**：属正常行为。静态自动多流仅针对静态 Shape 图；若业务输入仅在有限几个 shape 档位波动，建议先做静态分档编译再使用本工具。
4. **无 `msprof` 权限或离线纯图模式**：传入 `--no-msprof` 或使用 `analyze` 仅传 `--dump-dir` 可完成静/动态分类、纯串行拦截与流数剪枝，但此时无法识别核饱和、访存瓶颈与控核配额，落地前务必开启 `--verify` 实测确认。
