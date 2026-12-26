# 固件清单

设备固件由 [firmware.nix](../nixos/modules/hardware/firmware.nix) 从 `nixos/files/firmware/` 单独打包（不压缩：`hardware.firmwareCompression = "none"`），经 `/run/current-system/firmware` 与 `/lib/firmware` 提供给内核与用户态，避免引入体积庞大的完整 `linux-firmware`。

| 用途 | 路径 | 说明 |
| --- | --- | --- |
| Adreno 640 | `qcom/a630_sqe.fw`、`qcom/a640_gmu.bin`、`qcom/sm8150/a640_zap.*` | 原厂 vendor |
| ADSP | `adsp.mdt`、`adsp.bNN`、`adspr.jsn`、`adspua.jsn` | 原厂 modem |
| CDSP | `cdsp.mdt`、`cdsp.bNN`、`cdspr.jsn` | 原厂 modem；同步打入 initrd `/etc/firmware` 以便 ICC sync 前早期加载 |
| Face3D QSEE | `seccam64.{mdt,bNN}`、`faceid64.{mdt,bNN}` | 原厂 modem，由 QSEECom 加载的签名应用 |
| SLPI | `slpi.mdt`、`slpi.bNN`、`slpir.jsn`、`slpius.jsn` | 原厂 modem |
| Iris VPU | `qcom/sm8150/lmg820n/venus.mdt`、`venus.bNN` | 原厂 modem |
| MPSS | `modem.mdt`、`modem.bNN`、`modemr.jsn`、`modemuw.jsn`、`modem_pr/` | 原厂 modem |
| IPA GSI | `qcom/sm8150/lmg820n/ipa_fws.mdt`、`ipa_fws.bNN` | 原厂 modem，由 AP 通过 PAS 加载 |
| WLFW | `wlanmdsp.mbn` | 原厂 modem，由 `tqftpserv` 提供 |
| ath10k | `ath10k/WCN3990/hw1.0/{board.bin,firmware-5.bin}` | `board.bin` 来自原厂 Android `KR_ALL/bdwlan.bin`，`firmware-5.bin` 在构建期从 `pkgs.linux-firmware` 注入 |
| Bluetooth | `qca/lmg820n-crbtfw21.tlv`、`qca/lmg820n-crnv21.bin` | 原厂 vendor |
| TFA9872 | `Tfa9872.cnt`、`Speaker_afe_custom_topology.bin` | 扬声器 DSP 参数与拓扑 |
| QDSP6 音频校准 | `alphaplus_q6cal.bin` | 提取自原厂 ACDB 的 ADM 麦克风降噪/回声消除、蓝牙 SCO 上行与 CVP 蜂窝语音校准包 |
| LC898124EP1 OIS | `onnn/lc898124ep1-lgit-{1,2}.{pm,dm}` | 提取自原厂相机驱动 |

## 启动时服务与限制

- **出厂 MAC 注入**：`alphaplus-wifi-address.service` 与 `alphaplus-bluetooth-address.service` 在驱动加载前读取本机 `ftm` 分区，分别生成 `/run/alphaplus/firmware/ath10k/WCN3990/hw1.0/wlan_mac.bin` 和写入蓝牙公共地址。
- **Remoteproc 启动**：CDSP 由 initrd（`firmware_class.path=/etc/firmware`）在早期阶段加载以避免 ICC sync 释放 bootloader NoC 投票导致超时；`alphaplus-remoteproc-boot.service` 在本地文件系统就绪后拉起其余 offline remoteproc（ADSP、SLPI 与 MPSS）。
- **EFS 持久化副本**：`rmtfs` 首次启动前将物理 `modemst1` / `modemst2` / `fsg` / `fsc` 分区一次性镜像到 `/var/lib/rmtfs/`，并以 `-o /var/lib/rmtfs -s` 运行；Modem MCFG 与 NV 写入持久化在根文件系统副本中，既避免每次冷启动重复触发 MCFG 崩溃重启，也不修改物理 UFS EFS 分区。
