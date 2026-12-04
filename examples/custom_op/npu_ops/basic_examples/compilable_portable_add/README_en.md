# GE Custom Add: Online Compilation and Offline OM Delivery

[中文](README.md)

Both entries compile an Ascend C kernel during graph compilation and use the resulting binary for online execution. For offline delivery, they save the binary in the OM and restore it in a separate ACL process. Both implementations add two `[8192]` FP32 ND tensors element by element.

| Entry | Online compilation and execution | Offline OM serialization and recovery |
| --- | --- | --- |
| [C++](cpp/README_en.md) · RTC | `bash run_online.sh` | `bash run.sh` |
| [Python](python/README_en.md) · BiSheng | `bash run_online.sh` | `bash run_offline.sh` |

Run each command from the selected entry directory. The Python sample includes a [C++ and Python callback comparison](python/README_en.md#interface-mapping).
