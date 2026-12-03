# HostCpu Add 自定义算子样例

本目录按语言组织样例，C++ 与 Python 分别提供独立实现。两者共用同一算子契约——同时注册 HostCPU 与 Device 后端的 `AddCustom`——并覆盖三个验证场景：常量折叠（编译期 HostCpu 回调）、Host 运行期调度、Device 执行。

- [cpp](./cpp/README.md)：C++ ES 构图；`AddCustom` 同时实现 `HostCpuExecuteOp` 与 `EagerExecuteOp`（RTC 编译 Ascend C kernel），依次验证编译期常量折叠、运行期 Host 调度和 Device 执行。
- [python](./python/README.md)：Python 装饰器注册双后端 `AddCustom`（HostCpu 回调 + PyPTO kernel），验证同样的三个场景。
