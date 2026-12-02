# 显示、输入与图形

## 显示与 GPU

- **DPU + SW43410 面板**：从 bootloader 继承 `simple-framebuffer`（`0x9d200000`，18 MiB）及 7nm DSI PLL 状态后平滑接管；驱动 1440×3120@60 Hz 命令模式面板（4-lane D-PHY、DSC 1.1、920.1456 MHz），支持空闲 ULPS、44 µs DPU CPU latency QoS、首帧点亮背光（7–1023，BC DIM 平滑调光）及 DSPP IGC/PCC/GC 色彩管线。
- **色彩与内屏 EDR**：默认 ICC 配置使用原厂 SW43410 MP 的 RGB 色度和白点，以及 QDCM 的 gamma 2.2。原生 KWin 合成 Wayland HDR 内容时按背光余量提高高光亮度，并对 SDR 内容做补偿。HDR 窗口关闭后，背光恢复到之前的亮度。面板沿用 RGB888 DSC 链路。
- **屏幕亮度**：按内屏背光刻度计，原厂手动范围为 7–777。Plasma 滑块按硬件上限 1023 显示百分比，手动最高约 76%。自动亮度默认关闭，可在「通知和状态」中通过太阳图标切换。插件从 SensorProxy 读取照度，应用原厂 Android 12 的亮度曲线、分段回滞、2 秒提亮和 3 秒调暗延时，以及 4000–42000 lux 的强光档位。默认自动范围为 17–1023，自动模式下手动调光会保存照度和亮度作为偏好锚点。[统一 KWin 插件](../../nixos/pkgs/kwin-plugin/)
- **横握遮挡保护**：启用自动亮度且内屏亮起时，插件读取手机的物理方向。横握时接近传感器检测到遮挡，屏幕保持当前亮度。移开遮挡或转回竖握后，插件重新读取照度并恢复自动调光。
- **户外强光**：自动亮度接受到 20,000 lux 及以上的照度后，启动原厂面板对比度增强（ACE）。照度降至 9,000 lux 或更低并通过调暗延时后恢复，退出自动亮度、关屏或运行满 180 秒时也会恢复。机身温度达到 43°C 时关闭 ACE，并把背光上限降至 777。温度降至 42°C 以下时解除限制。
- **Adreno 640 与 Turnip**：`CONFIG_DRM_MSM=m` 由 `alphaplus-gpu-module.service` 在 rootfs 挂载后加载。Adreno 640 CCU 可能预读渲染目标所在 64 KiB 区域起点，内核保留 64 KiB VA 对齐 quirk，用户态 [`turnip-alphaplus`](../../nixos/pkgs/turnip/default.nix) 对分配基址做 64 KiB 对齐并替换系统 Freedreno Vulkan ICD。

## 物理输入与桌面适配

- **触摸屏** `lg,sw42000`（I2C17 / PDC90）以 panel follower 提供 Type-B 多点触控。PM8150 GPIO6 对应音量加，PON RESIN 对应音量减，PON PWRKEY 对应电源键，PM8150 GPIO1 对应 Google Assistant 侧键（`KEY_TV`）。
- **SDDM Wayland**（[sddm.nix](../../nixos/modules/desktop/sddm.nix)）：KWin 竖屏（3x 缩放）登录器，集成 `plasma-keyboard`、KWin 插件内电源键灭屏、30 秒空闲关屏（`alphaplus-sddm-idle`）与睡眠前关屏（`alphaplus-prepare-greeter-sleep`）。
- **Plasma 6 Wayland**（[plasma.nix](../../nixos/modules/desktop/plasma.nix)）：默认横屏 `Rotated270`、关闭自动旋转（`Never`）、电源键统一设为关闭屏幕（[powerdevilrc](../../nixos/files/desktop/user-config/powerdevilrc)）、集成 KDE Connect 与 Chromium，并通过 [input.nix](../../nixos/modules/desktop/input.nix) 编译 [`fcitx5-osk-alphaplus`](../../nixos/pkgs/fcitx5-osk/default.nix)（`zwp_input_panel_v1` 虚拟键盘 + `fcitx5-chinese-addons`）。
- **CPU 调度**：KWin Wayland 通过 systemd `CPUAffinity` 使用大核（CPU4–7）。`irqbalance` 在小核（CPU0–3）之间按负载为可迁移的设备 IRQ 选择单个 CPU。
- **统一 KWin 插件**（[`alphaplus-kwin-plugin`](../../nixos/pkgs/kwin-plugin/default.nix)）：
  - **自动亮度与户外强光**：管理 SensorProxy 照度、横握遮挡保护、SW43410 面板对比度增强（ACE，含 180 秒冷却）与机身温控降额，并提供系统托盘开关。
  - **虚拟键盘避让**：使用 Wayland 应用上报的光标矩形；屏幕键盘遮住浮动窗口里的光标时上移窗口至光标露出，键盘收起、切换活动窗口或光标不再被遮挡时复位，手动拖动/退出浮动/屏幕布局变化后放弃旧锚点。
  - **锁屏策略与 Greeter 电源键**：监听 KWin `lockStateChanged` 在锁屏时切回竖屏 `Normal` 并通过内存 `InputMethod::setInputMethodCommand()` 切至 `plasma-keyboard`（不改写 `kwinrc`），解锁后恢复并支持崩溃恢复；在 SDDM Greeter 中通过 `GlobalShortcut` 层级输入过滤器直接响应电源键灭屏。
  - **D-Bus 状态发布**：暴露 `org.alphaplus.KWinHelper`（`/org/alphaplus/KWinHelper`），向桌面辅助服务广播 `DSI-1` 旋转方向与虚拟键盘显隐状态。
- **桌面辅助用户服务**（[desktop-helpers](../../nixos/pkgs/desktop-helpers/default.nix)）：
  - `alphaplus-touchpad` 通过 uinput 将 SW42000 映射为虚拟触摸板 `LG G8 Touchpad`，并经 `org.alphaplus.KWinHelper` 获取面板方向与键盘显隐。解锁后，单按 Google Assistant 侧键显示或收起屏幕键盘，300 毫秒内连按两下切换触摸板和直接触摸。锁屏自动退回直接触摸，电源键关屏时有 1.2 秒防误触保护。
  - `alphaplus-audio-orientation` 经 `org.alphaplus.KWinHelper` 跟踪面板旋转并动态调整 PipeWire 立体声/单声道矩阵。
  - 屏幕键盘在桌面上贴着屏幕底边显示，覆盖与它重叠的任务栏区域，任务栏留在原位。

## 未实现

- **高级面板特性**：局部刷新（Partial Update）与息屏显示（AOD）尚未接入。
