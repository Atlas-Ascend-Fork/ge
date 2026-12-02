# OpEngine

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/custom\_op.h\>
- 库文件：libgraph.so

## 功能说明

自定义算子注册引擎枚举，用于`REG_OP_WITH_PRIORITY`宏与[`CustomOpCreatorRegister`](CustomOpCreatorRegister/CustomOpCreatorRegister_constructor_and_destructor.md)指定引擎参数的5参构造函数，声明算子注册到哪个执行引擎。

## 枚举定义

```c++
enum class OpEngine : uint32_t {
  kCustom = 0,
  kAiCore,
  kFftsPlus,
  kVectorCore,
  kDsa,
  kRts,
  kRtsFftsPlus,
  kHccl,
  kAiCpuFftsPlus,
  kAiCpuAscendFftsPlus,
  kAiCpuAscend,
  kAiCpu,
  kDvpp,
  kGeLocal,
  kHostCpu = 14,
};
```

## 枚举值说明

| 枚举值 | 数值 | 描述 |
| :----------- | :------: | :----------- |
| kCustom | 0 | 自定义引擎。 |
| kAiCore | 1 | AI Core（Cube/Vector核）。 |
| kFftsPlus | 2 | FFTS Plus流水线引擎。 |
| kVectorCore | 3 | Vector核。 |
| kDsa | 4 | DSA引擎。 |
| kRts | 5 | RTS运行时引擎。 |
| kRtsFftsPlus | 6 | RTS侧FFTS Plus。 |
| kHccl | 7 | HCCL通信引擎。 |
| kAiCpuFftsPlus | 8 | AICPU侧FFTS Plus。 |
| kAiCpuAscendFftsPlus | 9 | AICPU Ascend形态FFTS Plus。 |
| kAiCpuAscend | 10 | AICPU Ascend形态。 |
| kAiCpu | 11 | AICPU。 |
| kDvpp | 12 | DVPP（数字视觉预处理）。 |
| kGeLocal | 13 | GE本地引擎。 |
| kHostCpu | 14 | Host CPU。 |

## 约束说明

- 各引擎的可用性与芯片型号相关，实际部署时应以运行时查询结果为准。
