# 电源、充电与热管理

## 已实现

- **PMIC 与温度监测**：接入 PM8150/PM8150B/PM8150L SPMI、regmap、GPIO、RPMh regulator（`ldoc1`/`ldoc8` 映射为 XOB，`vreg_l11c_3p3` 使用 HPM，活跃 USB/显示 LDO 开启同步 ACK）与 PON；启用 `qcom,spmi-temp-alarm`（对齐原厂档位 1：95/115/145°C，critical 115°C）；`xo_therm`、`skin_therm`、`pa_therm0`、`pa_therm1` 温区经 `generic-adc-thermal` 读取 `pm8150_adc`/`pm8150l_adc`（关闭 `adc-tm5` 自主 BTM 轮询以避免与 `adc5` 仲裁器竞争，`skin-thermal` 5s/1s 轮询驱动 43°C HBM 降档冷却）。
- **双路并联充电**：内建 `qcom_pm8150b`（主充 / Gen4 FG，BL-T41 3.4 Ah / 3 A / 4.43 V 参数）、`qcom-i2c-pmic` 16-bit I2C 解复用父驱动与 `qcom_smb1355`（SE4 I2C `0x0c`）并联充电；由 TCPM / BC1.2 驱动 5/9 V PD、70% 并联 FCC 分配与 +50 mV FV 偏置，FG 基于 `mem-attn` 与 `msoc-delta` 上报标准电量与电流。
- **Qi 无线充电**：SE0（I²C `0x61`）的 IDT P9222 向 PM8150B DC 输入供电。`wireless` 电源节点上报连接状态和输入限额。驱动使用原厂异物检测参数，按接收器协商结果配置 BPP（6 V、750 mA）或 EPP（9 V、800 mA）。连续欠压中断触发 50 mA 降额，之后每 5 秒恢复一档。充电驱动处理 DC 反压锁存，并在 VASHDN 导致充电暂停时重启接收器。USB 输入优先，无线供电沿用充电阈值与旁路策略。电池达到 45°C 时暂停 DC 输入并请求发送端停止传输。驱动按原厂电量门槛发送 CS100，满充时将 DC 输入限额降至 500 mA。
- **VTS 温控与维护回睡**：`lg,alphaplus-charger` 结合 `xo`/`skin` 热敏电阻做温度估算（DCP/CDP/PD 亮屏 +4°C 补偿）与五档限流（10 / 38.5 / 39 / 40 / 43°C）。PM8150B 在 `temp-change` 中断线程里更新充电策略，挂起准备期间收到中断时将策略更新交由恢复阶段处理。PM8150B 充电看门狗通过 `wdog-bark` 唤醒并在中断线程内直接喂狗；并联充电的 SMB1355 看门狗（16 秒）在策略循环中维护。`alphaplus-suspend` 通过 `/sys/power/pm_wakeup_irq` 识别 `msoc-delta`、`wdog-snarl` 等维护唤醒，确认无用户输入与外部唤醒后自动回睡。每次进入 `mem` 前校验 `/sys/power/wakeup_count`，并区分唤醒中止与真实挂起失败。连续三次不足 10 秒的维护唤醒会结束回睡循环，计时包含挂起时间。
- **充电阈值与旁路供电**：在 Plasma 电源管理中设置充电范围，通过托盘「Bypass Charging」开关控制旁路供电。充电辅助程序将阈值和旁路状态写入内核，读回确认后保存到 `/var/lib/alphaplus-charge-control/settings.json`。启动服务在电池设备就绪后恢复设置。 [充电辅助程序](../../nixos/pkgs/bypass-charging/charge-control.cpp) · [启动服务](../../nixos/modules/hardware/charging.nix)
- **电池健康数据**：Gen4 燃料计在自动充电、上限为 100%、电池温度为 15–44.5°C 时，可从不高于 15% 的内部电量开始学习。充电正常终止后，驱动根据库仑计读数计算满充容量，在 PM8150 SDAM 中保存结果，并通过 `power_supply` 更新 UPower。驱动在启动时恢复已有的校准结果和有效循环记录。

## 限制与未实现

- **AOSD（AOSS Deep Sleep）被原厂 AOP 固件禁用**：`s2idle` 下 `/sys/kernel/debug/qcom_stats/aosd` 恒为 `Count: 0` 并非 Linux 侧阻塞，而是实机 `aop_a`/`aop_b` 量产固件（`AOP.HO.1.1-00231`，`OEM_IMAGE_VERSION_STRING=MCSBS8R3`，SHA-256 `3c0a8687fede3a69966cb4769fb4617cd06115f471f5d20cced3b2702ba00087`）在编译期禁用了 AOSD 入口。反汇编确认：`aop_sleep_main`（`0x0000c1ae..0x0000c1cc`）在使能触发 `aop_aoss_sleep`（`0x000e62b8`）的唯一中断 IRQ `126` 前读取 `0x000e0fd0`（`g_allow_aoss_sleep`），该值在 `DATA_RAM` 中初始化为 `0` 且全镜像无任何写回非零值的代码，同时未编入 `aoss_slp`/`cx_mol`/`ddr_mol` 等 QMP 调试开关。由于 AOP 镜像受 Secure Boot 签名保护，该机最深可用硬件休眠态为 `CXSD` + `DDR` 塌陷（`modem`/`adsp`/`cdsp`/`slpi` 均可正常休眠，待机功耗优化以提升 `cxsd`/`ddr` 连续驻留率与降低外设静态电流为主）。
- **外部计量校准**：USB 电流与 MID 电压直接读取 ADC5 原始转换，无出厂外接仪表校准补偿表。
