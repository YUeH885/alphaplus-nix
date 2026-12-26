# 音频与触觉

## 硬件拓扑

| 部件 | 接口 / 拓扑 | 功能 |
| --- | --- | --- |
| WCD9340（Tavil） | SLIMbus NGD@171c0000 | 主编解码器、MBHC 耳机检测、AMIC1–3 模拟麦 |
| ES9218P Quad DAC | `MultiMedia6` / `TERT_MI2S_RX`（SD1） | 有线耳机 DAC，支持 HiFi1（<50 Ω）/ HiFi2（50–600 Ω）电源切换、3 档阻抗自适应 THD 谐波补偿，以及原厂数字滤波器切换（`Es9218 Digital Filter`，默认 `Minimum Phase Fast` 对应原厂 `Short`，含全部 8 种内置滚降与 4 套原厂自定义 FIR） |
| TFA9872 + SMA6101 | `MultiMedia1` / `SEC_MI2S_RX`（48 kHz）、I2C4 `0x34` / `0x1e` | 底部扬声器（[Tfa9872.cnt](../../nixos/files/firmware/Tfa9872.cnt) `stereo` / `boombox` / `spkphone` / `combo` / `bypass` profile 热切换与 TFADSP 振幅保护）+ 顶部屏幕发声单元（原厂片内硬件 EQ `registers-of-eq`、Limiter 与 Brown-Out 保护）；SMA6101 SDO 强制高阻 |
| DisplayPort 音频 | `MultiMedia3` / `DISPLAY_PORT_RX` | 依据外接显示器 ELD 协商格式并在关屏前排空音频 |
| WCN3998 BT SCO | SLIMbus NGD@17240000（`SLIMBUS_7`） | 8 kHz CVSD / 16 kHz mSBC 硬件 SCO 卸载（`pipewire-spa-alphaplus`） |
| DW7800 | I2C4 `0x59` | `FF_RUMBLE` 线性马达，配合 `feedbackd` 与 [lg,alphaplus.json](../../nixos/files/feedbackd/themes/lg,alphaplus.json) |

## 用户空间路由与调音

- **ALSA 与 ACP**：`alsa-utils` overlay 注入 `00-alphaplus.conf` 初始化默认录音路由，[51-alphaplus.conf](../../nixos/files/alsa/51-alphaplus.conf) 将扬声器/听筒（`MultiMedia1` / `hw:0,0`）与有线耳机（`MultiMedia6` / `hw:0,6`）拆分到独立 QDSP6 前端避免切 Profile 时在播流漏至扬声器，[alsa-card-profile/](../../nixos/files/alsa-card-profile/) 定义 `Headphones`、`DisplayPort` 与 `Speakers` 互斥 Profile，以及 `AMIC3`（左）+ `AMIC1`（右）立体声麦与耳麦输入；`wireplumber` overlay 补丁在 `mpris-pause` 暂停播放器期间对关联媒体流施加临时 `softMute`，待重连至备选输出并排空暂停前残余缓冲后再自动解除。
- **动态声道跟随旋转与双扬声器声学校准**：`alphaplus-audio-orientation` 经 `org.alphaplus.KWinHelper` 监听 `DSI-1` 旋转方向，通过 [52-alphaplus-speaker-matrix.conf](../../nixos/files/wireplumber/wireplumber.conf.d/52-alphaplus-speaker-matrix.conf) 的 PipeWire `audioconvert.filter-graph.0` 在物理输出前完成逻辑声道旋转/混音，随后按原厂 `Speaker_cal.acdb`（`SND_DEVICE_LGE_OUT_PIEZO_STEREO_SPEAKER`，`dev=15`，`0x1031F`）对物理双扬声器施加校准：底部 TFA9872 做 `180°` 极性翻转（`-1.0`）以与顶部同相叠加；顶部 SMA6101 施加 `-6.0 dB` 响度匹配、8 阶低切保护（`70.5 / 118.7 / 118.7 / 124.9 Hz`）、`701.5 Hz / 2.96 kHz / 6.77 kHz` 频响补偿及满幅限幅。
- **桌面调音入口与持久化**：[audio-tuning/](../../nixos/pkgs/audio-tuning/) 提供 Plasma 系统托盘小程序 `org.alphaplus.audiotuning`（`Audio Tuning`），通过 `alsa-lib` 直接切换 `Es9218 Digital Filter` 与 `TFA9872 Profile` 并显示 ES9218P 当前增益档位与状态；配置保存于 `~/.config/alphaplus/audio-tuning.conf`，由用户态 `alphaplus-audio-tuning-restore.service` 在会话启动时自动恢复。
- **高采样率直通与扬声器锁频**：[audio.nix](../../nixos/modules/hardware/audio.nix) 与内核共同对有线耳机（`TERT_MI2S_RX`）放行 `44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz`（`S32_LE`）；[51-alphaplus-audio.conf](../../nixos/files/wireplumber/wireplumber.conf.d/51-alphaplus-audio.conf) 将扬声器节点锁定在 `48 kHz` 以匹配固定 `SEC_MI2S_RX` / TFADSP 后端。

## 蜂窝通话音频

- `imsd-media` 通过 PipeWire 处理 VoLTE 的 RTP 音频。Plasma Dialer 通过 `callaudiod` 选择通话时的音频设备。
- `alphaplus-call-audio` 根据 ModemManager 的通话状态启停 QDSP6 `VoiceMMode1`。下行使用 `SEC_MI2S_RX`，上行使用 WCD9340 的 `SLIMBUS_0_TX`。

## 未实现

- **高通 ADSP ACDB 与 Fluence 多麦降噪**：主线 QDSP6 未实现完整的 ACDB 动态拓扑/参数加载与 ADSP Fluence 降噪框架；外放基础声学校准已通过 PipeWire `filter-graph` 替代，不计划在内核硬搬完整 ACDB 加载器。
- **双扬声器可选动态后处理（DTS:X）**：原厂开启 DTS:X 时会额外叠加 `libeaglecore.so` 中的 `lg_stereo_spkr_alpha_music1/2` 与闭源动态响度/低音模块，暂未作为可选预设接入。
- **FM 收音接收**：主线缺少控制协议驱动与 AFE 后端路由。
- **AMIC4 麦克风**：实测仅为底噪（疑似韩版未贴片或偏置特殊），未开放为可用输入。
