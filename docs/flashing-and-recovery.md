# 刷写与回滚

所有部署操作限定于 `boot_a`、`product_a` 与 `linux` 分区，**不要改动原厂 `_b` 槽位**。

## 分区布局

| 分区标签 | 文件系统 / 大小 | 用途 |
| --- | --- | --- |
| `boot_a` | Android boot image | 存放 U-Boot 二级引导镜像（含图形菜单、Fastboot 与 extlinux） |
| `dtbo_a` | 原厂 DTBO | 保留原厂不动；`boot.img` 内置对应 [base.dtb](../nixos/pkgs/boot/base.dtb) |
| `product_a` | ext4 / 2 GiB | 挂载为 `/boot`，保存内核、initrd、DTB 与 `/extlinux/extlinux.conf` |
| `userdata` | Android `/data` / 剩余空间 | 保留原起始扇区，从尾部划出 NixOS 所需空间 |
| `linux` | F2FS / 64 GiB | 从 `userdata` 尾部划出，挂载为 `/`，启用 `zstd` 全文件压缩、`compress_chksum`、`data_flush`、`fsync_mode=strict`、`atgc`、`gc_merge`、`lazytime`、`checkpoint_merge` 与 `errors=remount-ro` |

系统启动后由 `qbootctl.service` 调用 `qbootctl -m` 标记当前槽位启动成功。

## 刷写 U-Boot

仅在 U-Boot 或启动镜像变动时更新：

```bash
# 通过 SSH 上传并刷写（自带上传与回读 SHA-256 校验）
tools/flash-boot.sh
```

处于 Fastboot 模式时也可本地构建后直接刷写：

```bash
tools/build-images.sh boot
fastboot flash boot_a dist/boot.img
fastboot reboot
```

## 从 userdata 划出 linux 分区

首次安装前，将 Android 应用数据和内置存储里的文件备份到电脑。`userdata` 由两个 Android 槽位共用，重新格式化会清除 `/data`。标准 `rootfs.f2fs` 是 Android sparse 镜像，按 **64 GiB** 的展开大小预留空间。 [镜像定义](../flake.nix)

### 1. 导出 UFS 并备份 GPT

从 `_a` 槽位开机，U-Boot 菜单默认显示 3 秒后引导 Linux；在启动时按住音量减可让菜单停留。选择 `USB mass storage (UFS LUN0)`，用数据线连接 Linux 电脑。电脑会看到一块新磁盘。用实际磁盘名替换下文的 `/dev/sdX`，确认磁盘包含 `product_a`、`userdata` 和 `grow`。卸载电脑自动挂载的所有该磁盘分区，再继续操作。 [U-Boot UMS 文档](https://docs.u-boot.org/en/latest/usage/cmd/ums.html)

```bash
lsblk -o NAME,SIZE,TYPE,FSTYPE,PARTLABEL,MOUNTPOINTS
disk=/dev/sdX
sudo blockdev --getss "$disk"
sudo sfdisk --dump "$disk" > lmg820n-gpt-before.sfdisk
sudo env LC_ALL=C sfdisk --verify "$disk"
```

保留原始 GPT 文件，确认校验输出显示 `No errors detected.` 后继续。若已存在至少 64 GiB 的 `linux`，可跳过分区步骤。

### 2. 计算边界并处理 Android 文件系统

`sfdisk` 的 `start` 和 `size` 均使用磁盘逻辑扇区，以备份中的 `sector-size` 为准。以逻辑扇区为 4096 字节的 LM-G820N 为例，64 GiB 对应 `16777216` 扇区。新建 `linux` 时，从旧 `userdata` 的末尾向前预留 64 GiB，起点再向下对齐到 1 MiB。下列两个输入值来自示例分区表，应换成自己的 `userdata` 数值。

```bash
userdata_start=4205192
userdata_old_size=26638706
sector_bytes=$(sudo blockdev --getss "$disk")
linux_size=$((64 * 1024 * 1024 * 1024 / sector_bytes))
alignment=$((1024 * 1024 / sector_bytes))
linux_start=$(((userdata_start + userdata_old_size - linux_size) / alignment * alignment))
userdata_new_size=$((linux_start - userdata_start))
printf 'userdata size=%s; linux start=%s, size=%s\n' "$userdata_new_size" "$linux_start" "$linux_size"
```

示例结果为 `userdata size=9861240`、`linux start=14066432, size=16777216`。确认新 `userdata` 能容纳 Android 数据，且两个分区都位于原 `userdata` 范围内，`grow` 的位置保持原样。

- **备份后重建 Android 数据**。备份完成后直接进行下一步。新 GPT 校验通过后，再通过原厂恢复环境重建 `/data`。

### 3. 写入并校验新 GPT

复制 `lmg820n-gpt-before.sfdisk` 为 `lmg820n-gpt-after.sfdisk` 并编辑副本。只替换 `userdata` 那一行的 `size=` 值，保留编号、起点、类型 GUID 和分区 UUID。在副本末尾按以下格式新增 `linux` 条目，填入实际磁盘路径、空闲分区号和刚算出的数值。示例使用 32 号分区。

```text
/dev/sdX32 : start=14066432, size=16777216, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="linux"
```

分区名 `linux` 是 GPT 标签，NixOS 按 `PARTLABEL=linux` 挂载根文件系统。先检查差异并预演。确认只有预期的分区条目改动后再写入。两个 `--wipe` 选项保留现有文件系统签名。 [sfdisk 手册](https://github.com/util-linux/util-linux/blob/master/disk-utils/sfdisk.8.adoc)

```bash
diff -u lmg820n-gpt-before.sfdisk lmg820n-gpt-after.sfdisk
sudo sfdisk --no-act --wipe never --wipe-partitions never "$disk" < lmg820n-gpt-after.sfdisk
```

```bash
sudo sfdisk --lock --wipe never --wipe-partitions never "$disk" < lmg820n-gpt-after.sfdisk
sudo env LC_ALL=C sfdisk --verify "$disk"
sudo sfdisk --dump "$disk"
sync
```

校验输出应显示 `No errors detected.`。确认 `userdata.start + userdata.size = linux.start`，且 `linux` 至少 64 GiB。对照备份核对 `grow` 和原厂槽位的条目。

要重建 Android 数据时，退出 UMS，在原厂恢复环境执行恢复出厂设置。随后重新进入 U-Boot UMS，核对 GPT 校验、`linux` 的位置和容量，再刷 NixOS 镜像。

## 刷写系统镜像

首次安装或全量重刷时，通过 Fastboot 刷写 `product_a` 与 `linux`（先进入桌面后再通过 NetworkManager 连接 Wi-Fi）：

```bash
tools/build-images.sh rootfs
fastboot flash product_a dist/boot.ext4
fastboot flash linux dist/rootfs.f2fs
fastboot reboot
```

## 在线更新

- 工作站部署：`tools/deploy-nixos.sh`
- 设备本机更新（复用 R2 缓存）：`sudo nixos-rebuild switch --flake github:YUeH885/alphaplus-nix#alphaplus`

## 排障与回滚

内核控制台、pmsg 与 kmsg 转储由 `ramoops@b0000000`（1 MiB、`ecc-size=16`、`max-reason=0`：`record=128 KiB×4`、`console=256 KiB`、`pmsg=256 KiB`）直接写入 DRAM，无需依赖 UFS 或中断。系统默认开启 `loglevel=7`、`printk.time=1` 与 `printk.always_kmsg_dump=1`：`console-ramoops-0` 实时记录带时间戳的 `EMERG..INFO` 内核日志，`dmesg-ramoops-*` 在 Oops/Panic 及紧急重启/正常关机重启（`KMSG_DUMP_EMERG` / `KMSG_DUMP_SHUTDOWN`）时都会转储完整内核缓冲。重启或异常复位时，内核以 `reboot=w` 调用 `qcom_scm` `DEASSERT_PS_HOLD`（`0x02000902`）保持 PM8150 `WARM_RESET` 触发 DRAM 自刷新；随后 LG ABL 将 `0xb0000000..0xb00fffff` 备份至 UFS `pstore` 分区并执行冷重启，U-Boot 启动内核前将前 1 MiB 回搬到 `0xb0000000`，由 `systemd-pstore.service` 提取至 `/var/lib/systemd/pstore/`，`alphaplus-pstore-archive.service` 按每次启动归档到 `/var/lib/systemd/pstore/history/`（更新 `latest` 软链并保留最近 20 次），最后由 `alphaplus-pstore-clear.service` 清零 `pstore` 分区前 1 MiB。

```bash
ssh root@alphaplus 'journalctl -b -1 -k --no-pager'
ssh root@alphaplus 'ls -la /var/lib/systemd/pstore/history/ /var/lib/systemd/pstore/latest/'
```

- **回滚系统/内核**：重启时在 U-Boot 菜单进入 `Boot Linux from UFS (NixOS)`（`sysboot -p`）选择上一条 generation，或在系统内运行 `nixos-rebuild switch --rollback`。
- **回滚 U-Boot**：用保留的可用 `boot.img` 重新执行 `fastboot flash boot_a`。
