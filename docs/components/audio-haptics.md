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

- **ALSA 与 ACP**：`alsa-utils` overlay 注入 `00-alphaplus.conf` 初始化默认录音路由，[51-alphaplus.conf](../../nixos/files/alsa/51-alphaplus.conf) 将扬声器/听筒（`MultiMedia1` / `hw:0,0`）与有线耳机（`MultiMedia6` / `hw:0,6`）拆分到独立 QDSP6 前端避免切 Profile 时在播流漏至扬声器，[alsa-card-profile/](../../nixos/files/alsa-card-profile/) 定义 `Headphones`、`DisplayPort` 与 `Speakers` 互斥 Profile，以及 `AMIC1`（底麦主声道）+ `AMIC3`（顶麦参考声道）双麦与耳麦输入；`wireplumber` overlay 补丁在 `mpris-pause` 暂停播放器期间对关联媒体流施加临时 `softMute`，待重连至备选输出并排空暂停前残余缓冲后再自动解除。
- **动态声道跟随旋转与双扬声器声学校准**：`alphaplus-audio-orientation` 经 `org.alphaplus.KWinHelper` 监听 `DSI-1` 旋转方向，通过 [52-alphaplus-speaker-matrix.conf](../../nixos/files/wireplumber/wireplumber.conf.d/52-alphaplus-speaker-matrix.conf) 的 PipeWire `audioconvert.filter-graph.0` 在物理输出前完成逻辑声道旋转/混音，随后按原厂 `Speaker_cal.acdb`（`SND_DEVICE_LGE_OUT_PIEZO_STEREO_SPEAKER`，`dev=15`，`0x1031F`）对物理双扬声器施加校准：底部 TFA9872 做 `180°` 极性翻转（`-1.0`）以与顶部同相叠加；顶部 SMA6101 施加 `-6.0 dB` 响度匹配、8 阶低切保护（`70.5 / 118.7 / 118.7 / 124.9 Hz`）、`701.5 Hz / 2.96 kHz / 6.77 kHz` 频响补偿及满幅限幅。
- **QDSP6 麦克风降噪与回声消除（ADM TX）**：`q6core` 读取 [alphaplus_q6cal.bin](../../nixos/files/firmware/alphaplus_q6cal.bin) 中的原厂 SM8150 静态内置拓扑校准包，经 `q6adm`（`ADM_CMD_DEVICE_OPEN_V6` + 回声参考 + `ADM_CMD_SHARED_MEM_MAP_REGIONS` + `ADM_CMD_SET_PP_PARAMS_V6` 带外参数下发）与 `q6core_register_topology()` 为 `SLIMBUS_0_TX` 与 `SLIMBUS_7_TX`（蓝牙 SCO 上行）启用硬件 DSP。机身与有线耳麦由 `Q6ADM TX Profile` 控制并在录音中实时热切换 6 档原厂配置：`Speaker ECNS`（默认，`0x1000b001` NXP 双麦降噪 + `SEC_MI2S_RX` 回声参考）、`Handset ECNS`（`0x1000b001` 近场双麦 + AEC）、`Camcorder NS`（`0x1000bffa` NXP LVACFQ 立体声抗风噪）、`Stereo MBDRC`（`0x10010316` 立体声 2 段动态压限/噪声门）、`Headset ECNS`（`0x1000b000` 单麦耳麦 + `TERT_MI2S_RX` 回声参考）与 `Unprocessed`（原始直通）；蓝牙 SCO 上行由独立的 `Q6ADM BT TX Profile` 控制（默认 `BT SCO ECNS`，采用 `Bluetooth_cal.acdb` `0x1000b000` 单麦 NXP ECNS + `SLIMBUS_7_RX` 回声参考，可实时热切至 `Unprocessed` 以兼容耳机端自带 NREC）；各档位按 COPP 隔离以在切换时重置 AEC 自适应状态。
- **桌面调音入口与自动路由**：[audio-tuning/](../../nixos/pkgs/audio-tuning/) 提供 Plasma 系统托盘小程序 `org.alphaplus.audiotuning`（`Audio Tuning`），通过 `alsa-lib` 直接切换 `Es9218 Digital Filter`、`TFA9872 Profile`、`Q6ADM TX Profile`（默认 `Auto (By Route)` 并显示当前生效档位）与 `Bluetooth SCO Mic ECNS`（`Q6ADM BT TX Profile`）开关，同时显示 ES9218P 当前增益档位与状态；配置保存于 `~/.config/alphaplus/audio-tuning.conf`，由用户态常驻服务 `alphaplus-audio-tuningd.service` 在会话启动时恢复持久化配置，并在 `Auto` 模式下同时监听 ALSA 路由控件事件与 PipeWire 节点状态，自动在 `Headset ECNS` / `Handset ECNS` / `Camcorder NS`（相机与录音并发且无音频播放的本地录像场景）/ `Speaker ECNS` 间切换。
- **高采样率直通与扬声器锁频**：[audio.nix](../../nixos/modules/hardware/audio.nix) 与内核共同对有线耳机（`TERT_MI2S_RX`）放行 `44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz`（`S32_LE`）；[51-alphaplus-audio.conf](../../nixos/files/wireplumber/wireplumber.conf.d/51-alphaplus-audio.conf) 将扬声器节点锁定在 `48 kHz` 以匹配固定 `SEC_MI2S_RX` / TFADSP 后端。

## 蜂窝通话音频

- `imsd-media` 通过 PipeWire 处理 VoLTE 的 RTP 音频。Plasma Dialer 通过 `callaudiod` 选择通话时的音频设备。
- `alphaplus-call-audio` 根据 ModemManager 的通话状态启停 QDSP6 `VoiceMMode1`（16 kHz，支持 1–2 声道上行及 `SLIMBUS_7_RX/TX` 蓝牙 SCO 语音路由），并在通话期间订阅 ALSA 控件事件，按当前听筒/免提/耳麦/无麦有线耳机/蓝牙路由实时切换 `Q6Voice Profile`（`Handset DMIC` / `Speaker DMIC` / `Headset SMIC` / `Bluetooth SCO`）、`VoiceMMode1` RX/TX 后端与主副麦声道顺序，挂断后恢复默认双麦顺序。
- 内核 `q6cvp` / `q6mvm` / `q6voice` 完整实现 CVD 共享内存物理映射（`VSS_IMEMORY_CMD_MAP_PHYSICAL` / `UNMAP`）、`VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V3`、CVP API v2 通道配置、拓扑提交、`VSS_IVOCPROC_CMD_REGISTER_DEVICE_CONFIG` 与 `VSS_ICOMMON_CMD_SET_PARAM_V3` 带外下发，支持活动语音会话热重载 `Q6Voice Profile` 并加载原厂 NXP 语音上下行校准（`0x1000b001` / `0x1000b000` / `0x1000b100`）。

## 未实现

- **高通动态 FastRPC Fluence（`.so.1`）模块**：原厂 `0x10000005`（`fluence_ef_module_fv9.so.1`）与 `0x10000003`（`smecns_v2_module_fv9.so.1`）依赖 Android `adsprpcd` 动态加载，未启用；麦克风降噪、回声消除与通话处理已全面采用原厂静态内置在 `adsp.b*` 中的 NXP `0x1000b001` / `0x1000b000` / `0x1000bffa` / `0x1000b100` 与 `0x10010316` 拓扑。
- **双扬声器可选动态后处理（DTS:X）**：原厂开启 DTS:X 时会额外叠加 `libeaglecore.so` 中的 `lg_stereo_spkr_alpha_music1/2` 与闭源动态响度/低音模块，暂未作为可选预设接入。
- **FM 收音接收**：主线缺少控制协议驱动与 AFE 后端路由。
- **AMIC4 麦克风**：实测仅为底噪（疑似韩版未贴片或偏置特殊），未开放为可用输入。
