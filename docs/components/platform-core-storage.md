# 平台核心与存储

## 已实现

- **SoC 与总线**：SM8150 时钟、PM8150/PM8150B/PM8150L RPMh regulator、GDSC、NoC、LLCC、TLMM、PDC、QUP GENI I2C/SPI、`crypto@1dfa000`（QCE），以及 `qcom,sm8150-cpufreq-hw`（LMH/DCVSH 调频）与 CPU PMU（`CONFIG_PERF_EVENTS=y`）。
- **存储与根文件系统**：
  - UFS（`qcom,sm8150-ufshc`、QMP UFS PHY、`CONFIG_SCSI_UFS_BSG=y`）内建于内核；MicroSD（SDHCI，GPIO96 卡槽检测）可用。
  - `PARTLABEL=product_a`（2 GiB ext4）挂载为 `/boot`，`PARTLABEL=linux`（64 GiB F2FS，`zstd` 全文件压缩、`compress_chksum`、`data_flush`、`fsync_mode=strict`、`atgc`、`gc_merge`、`lazytime`、`checkpoint_merge`、`errors=remount-ro`，并设 `cp_interval=20` 及激活阶段 `sync -f /etc /var/lib/nixos`）挂载为 `/`。
  - 内存压缩使用无盘 `memcomp`（`CONFIG_MEMCOMP=y`，`zsmalloc` 后端，关闭 `zram`/`zswap`），默认压缩器为 `zstd`；`crypto/zstd` 拆分每 CPU 的 `cctx`/`dctx` 持久工作区并在 `<= PAGE_SIZE` 单页快路径采用 Level `-1`（`ZSTD_fast`、关闭字面量 Huffman），大块与多段流式路径保持默认 Level `3`。
- **引导链与 Slot 确认**：ABL 从 `boot_a` 加载 U-Boot（`lmg820n_defconfig`，保留 `simple-framebuffer`，支持图形菜单、USB Fastboot、CDC ACM、UMS 与 UEFI 入口），默认通过 `extlinux` 读取 `/boot/extlinux/extlinux.conf` 引导 NixOS（支持 `sysboot -p` 选旧条目）；启动后 `qbootctl.service` 执行 `qbootctl -m` 确认槽位健康。
- **看门狗与崩溃日志**：`qcom-wdt` 在系统挂起时暂停、唤醒后恢复，并将 `wdt_bark` 保持在 CPU0；内核通过 `reboot=w`、`loglevel=7`、`printk.time=1`、`printk.always_kmsg_dump=1` 与 `ramoops@b0000000`（1 MiB、`ecc=16`、`max-reason=0`）走 `qcom_scm` `DEASSERT_PS_HOLD` 热重启保留详细控制台日志与非 Oops/Panic 转储，由 ABL 备份到 UFS `pstore` 分区、U-Boot 回搬至 `0xb0000000`，再经 `systemd-pstore.service` 提取、`alphaplus-pstore-archive.service` 按启动归档至 `/var/lib/systemd/pstore/history/`（保留最近 20 次）并由 `alphaplus-pstore-clear.service` 清零分区；`alphaplus-pmic-reset-log.service` 在每次启动时记录 PM8150/PM8150B/PM8150L 的 PON/PBS/SPMI 寄存器及 `0xb02c0000` XBL/ABL 复位摘要。

## 限制与未实现

- **TDMB 广播**：韩国版 `spi8`（`0xa80000`）`lge,tdmb` 无内核驱动。
