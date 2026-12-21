# GEFinalizeV2

## 头文件/库文件

- 头文件：\#include <ge/ge\_api\_v2.h\>
- 库文件：libge\_runner\_v2.so

## 功能说明

GE退出，释放GE相关资源。

在该接口内，默认增加2000ms延时（实际最大延时可达2000ms），用于Device业务日志回传，保证ERROR级别和EVENT级别日志不丢失，您可以将**ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT**环境变量设置为0（命令示例：**export ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT=0**），去除该默认延时。

关于**ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT**环境变量的详细描述请参见《[环境变量参考](https://gitcode.com/cann/docs/blob/master/docs/zh/env-vars/README.md)》。

## 函数原型

```c++
Status GEFinalizeV2()
```

## 参数说明

无

## 返回值说明

无

## 约束说明

- 应用调用[GEInitializeV2](GEInitializeV2.md)成功后，应在GE业务结束且异步任务全部完成后、进程退出前，调用本接口释放资源。
- 避免在进程退出阶段的全局或静态对象析构函数中调用本接口。此时，GE依赖的单例可能已被销毁，导致进程异常退出。
