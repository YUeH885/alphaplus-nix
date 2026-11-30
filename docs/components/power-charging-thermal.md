# 电源、充电与热管理

## 已实现

- **PMIC 与温度监测**：接入 PM8150/PM8150B/PM8150L SPMI、regmap、GPIO、RPMh regulator 与 PON；启用 `qcom,spmi-temp-alarm` 及 `qcom,spmi-adc-tm5`（`wp_therm`、`xo_therm`、`skin_therm`、`pa_therm0`、`pa_therm1` 五路温度通道，125°C passive trip）。
- **双路并联充电**：内建 `qcom_pm8150b`（主充 / Gen4 FG，BL-T41 3.4 Ah / 3 A / 4.43 V 参数）、`qcom-i2c-pmic` 16-bit I2C 解复用父驱动与 `qcom_smb1355`（SE4 I2C `0x0c`）并联充电；由 TCPM / BC1.2 驱动 5/9 V PD、70% 并联 FCC 分配与 +50 mV FV 偏置，FG 基于 `mem-attn` 与 `msoc-delta` 上报标准电量与电流。
- **Qi 无线充电**：SE0（I²C `0x61`）的 IDT P9222 向 PM8150B DC 输入供电。`wireless` 电源节点上报连接状态和输入限额。驱动使用原厂异物检测参数，按接收器协商结果配置 BPP（6 V、750 mA）或 EPP（9 V、800 mA）。连续欠压中断触发 50 mA 降额，之后每 5 秒恢复一档。充电驱动处理 DC 反压锁存，并在 VASHDN 导致充电暂停时重启接收器。USB 输入优先，无线供电沿用充电阈值与旁路策略。电池达到 45°C 时暂停 DC 输入并请求发送端停止传输。驱动按原厂电量门槛发送 CS100，满充时将 DC 输入限额降至 500 mA。
- **VTS 温控与维护回睡**：`lg,alphaplus-charger` 结合 `xo`/`skin` 热敏电阻做 VTS 估算（DCP/CDP/PD 亮屏 +4°C 补偿）与五档限流（10 / 38.5 / 39 / 40 / 43°C）。主/并充 watchdog（64s / 16s）在挂起时支持 bark 唤醒喂狗，配合 `systemd-suspend.service` 的 `alphaplus-suspend` 包装器通过 `/sys/power/pm_wakeup_irq` 识别维护唤醒，确认无用户输入与外部唤醒后自动回睡。
- **充电阈值与旁路供电**：在 Plasma 电源管理中设置充电范围，通过托盘「Bypass Charging」开关控制旁路供电。充电辅助程序将阈值和旁路状态写入内核，读回确认后保存到 `/var/lib/alphaplus-charge-control/settings.json`。启动服务在电池设备就绪后恢复设置。 [充电辅助程序](../../nixos/pkgs/bypass-charging/charge-control.cpp) · [启动服务](../../nixos/modules/hardware/charging.nix)
- **电池健康数据**：Gen4 燃料计在自动充电、上限为 100%、电池温度为 15–44.5°C 时，可从不高于 15% 的内部电量开始学习。充电正常终止后，驱动根据库仑计读数计算满充容量，在 PM8150 SDAM 中保存结果，并通过 `power_supply` 更新 UPower。驱动在启动时恢复已有的校准结果和有效循环记录。

## 未实现

- **外部计量校准**：USB 电流与 MID 电压直接读取 ADC5 原始转换，无出厂外接仪表校准补偿表。
