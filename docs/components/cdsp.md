# CDSP 计算

## 已实现

- **内核与进程间通信**：DTS 启用 `remoteproc_cdsp`（`0x08300000`、`cdsp_mem` 55 MiB、`cdsp.mdt`）、GLINK 通道、`qcom,non-secure-domain` 与 coherent context bank CB1–CB8；`cdsp.*` 固件同步打入 initrd `/etc/firmware`（`firmware_class.path=/etc/firmware`）以确保在 ICC sync 前启动；`qcom_pd_mapper` 注册 `msm/cdsp/root_pd`（instance `76`）；FastRPC 支持并发发送。
- **用户空间共享库**：[sensors.nix](../../nixos/modules/hardware/sensors.nix) 将 `nixos/files/cdsp/` 中的原厂 CDSP shell 与基础库打包至 `/usr/share/qcom/sm8150/LG/alphaplus/dsp/cdsp/`，配合 `hexagonrpcd`（`-u` 无签名模式）运行；测试向量位于 [tools/hw-tests/cdsp](../../tools/hw-tests/cdsp)。

## 深度睡眠

原厂 CDSP 固件会启动静态 Face3D 保护域。它等待原厂 Proxy 创建 `P2M_BOX`，等待路径上的定时器调用失败会使线程持续轮询，QuRT 因此无法进入全线程等待状态。

[Face3D 服务](../../nixos/modules/hardware/face3d.nix) 默认启用，在 CDSP FastRPC listener 就绪后加载原厂签名的 `seccam64` 和 `faceid64`。原生 Linux 客户端经 QSEECom 建立会话和注册 `CP_CDSP` 保护缓冲区，再向 `faceid64` 分块上传模型与校准数据。本机 ToF 校准来自只读挂载的 `drm:/tof/pmd.spc`。原厂 `LibFFE.fr3d` 模型、`libface_proxy_skel.so` 及其两项 CDSP 依赖随 Nix 包提供。

客户端经 FastRPC 完成 Proxy、深度和 SDK 初始化后释放计算投票。SM8150 内核为 CDSP 内存互连保留原厂 `1 MiB/s` 的运行态投票。

退出时，客户端关闭 `faceid64` 会话、释放 FastRPC 句柄与保护缓冲区，但不调用 `face_proxy_finalize`（该方法在当前主线 FastRPC 驱动下会触发静态 Face3D 保护域缓存清理异常，导致 CDSP 崩溃），以保证正常停机、重启及显式停止服务时不引发 CDSP 复位。当 CDSP 发生意外崩溃重启（或在同一 CDSP 生命周期内重新初始化触发复位）时，内核通过 remoteproc 恢复 CDSP，systemd 等待 udev 初始化 `/dev/fastrpc-cdsp-secure`，再依次拉起 CDSP root listener 与 Face3D。显式停止 Face3D 后，服务保持停止。

## FC4 推理部署取舍

相机的 `fc4_awb.onnx`（19.87 MB）与场景分类器 `wb_graph_*.onnx`（35 KB）保持运行在 CPU 4 线程 ONNX Runtime 上，暂不迁移至 CDSP/HTA：

- 原厂 `libhta_dsp_skel.so` 与专有 SNPE DLC 绑定 Bionic/SNPE 接口，且缺少 `fc4_awb` 的标准 ONNX->HTA 编译链；
- 实机上 CPU 4 线程活跃推理约 `41–63 ms` / `10 Hz`（不阻塞 30/60/120 fps 帧流），静止节流态 `< 1 ms/s`，收益远小于维护独立常驻 CDSP 守护进程与跨进程 IPC 的复杂度。

## 限制与未实现

- **动态 User PD 并发上限**：CDSP 固件内部动态 User PD 上限为 6 个会话，多任务场景需要常驻守护进程复用句柄。
- **HVX 与神经网络运行时**：尚无 HVX 向量计算负载或通用的 CDSP 神经网络推理栈集成。
