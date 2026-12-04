# GE 自定义 Add：在线编译与离线 OM 交付

[English](README_en.md)

C++ 和 Python 入口都在图编译期编译 Ascend C kernel，在线执行时使用编译产物，离线交付时将编译产物写入 OM 并在独立 ACL 进程中恢复。两种实现都计算两个 `[8192]` FP32 ND 张量的逐元素和。

| 入口 | 在线编译与执行 | 离线 OM 序列化与恢复 |
| --- | --- | --- |
| [C++](cpp/README.md) · RTC | `bash run_online.sh` | `bash run.sh` |
| [Python](python/README.md) · BiSheng | `bash run_online.sh` | `bash run_offline.sh` |

在所选入口目录执行命令。Python 样例提供 [C++ 与 Python 回调对照](python/README.md#接口对照)。
