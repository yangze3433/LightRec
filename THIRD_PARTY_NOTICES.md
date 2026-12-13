# 第三方组件

LightRec 构建时从 [Intel libvpl v2.15.0](https://github.com/intel/libvpl/tree/v2.15.0) 获取调度库源码。构建脚本校验压缩包 SHA-256，并将调度库静态链接到程序。

调度库版权归 Intel Corporation 所有，使用 MIT 许可证。完整原文见 [Intel-VPL-LICENSE.txt](Intel-VPL-LICENSE.txt)，同时嵌入程序资源 104。分发构建产物时请一并保留 [项目许可证](LICENSE) 和上述第三方声明。

Windows 系统组件和 Intel 显卡驱动由运行环境提供。可选的测试工具 Python、PyAV、NumPy 需单独安装，不随程序分发。
