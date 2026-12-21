# aclgrphBuildFinalize

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <ge/ge\_ir\_build.h\>
- 库文件：libge\_compiler.so

## 功能说明

系统完成模型构建后，通过该接口释放资源。

## 函数原型

```c++
void aclgrphBuildFinalize()
```

## 参数说明

无

## 返回值说明

无

## 约束说明

- 应用调用[aclgrphBuildInitialize](aclgrphBuildInitialize.md)成功后，应在全部模型构建任务结束后、进程退出前，显式调用本接口一次。
- 避免在进程退出阶段的全局或静态对象析构函数中调用本接口。此时，GE依赖的单例可能已被销毁，导致进程异常退出。
