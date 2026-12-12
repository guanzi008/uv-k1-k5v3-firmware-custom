# K10 Pro 原厂数据与 App 布局

`K10ProAppsTx` 是工作台发布用的收发版。它用当前 F4HWN K10 Pro 主程序、原厂 K8 信道布局和 TonTo K10 `.app` 接口。手台长按 `6` 进入 Apps。官方 CPS 运行在原有的 K8 会话上。GitHub Pages 工作台在正常开机时经 USB 管理逻辑槽号。主固件可用网页的 USB 安装或官方 CPS，通过原厂 BL 升级。

主屏按 PTT 使用原厂频段策略和本机校准发射。主屏短按 `0` 打开 FM 并恢复 FM 台位，长按 `0` 可开始输入带前导零的数字。收音页用 `BAND` 切换 FM／长波／中波／短波，用 `VFO/MR` 切换台位，用原厂数字操作调台，按 `EXIT` 返回主屏。已有的 `# → 0` 和收音机侧键继续恢复上次使用的波段。收音操作集中在收音页。

此预设保留常规收发、APRS 收发和 App 加载空间。由于片内应用容量限制，内置频谱、APRS 历史菜单及定时睡眠使用其他原有预设。

前 `0x200000` 字节保留给原厂数据。信道、VFO、属性、通用配置、广播、校准、开机图、字库、APRS 与 Si4732 补丁各自沿用原厂偏移。面板、CPS 和加载器的写入路径以实际支持的原厂字段为边界，局部写入保留同扇区相邻字节。CPS 通用读写沿用现有公开表和保护规则。

| 外置 NOR 地址（含首尾） | 大小 | 用途 |
| --- | ---: | --- |
| `0x000000–0x1FFFFF` | 2 MiB | 原厂数据与保留区 |
| `0x200000–0x201FFF` | 8 KiB | App 归属签名与安装事务头，已装列表由槽头读取 |
| `0x202000–0x203FFF` | 8 KiB | 安装、更新或删除的整槽暂存 |
| `0x204000–0x25DFFF` | 360 KiB | App 槽 0–44，一个 8 KiB |
| `0x25E000–0x25FFFF` | 8 KiB | 槽 45，预留给 TonTo 兼容字库 |
| `0x260000–0x263FFF` | 16 KiB | 原厂数据写入日志，支持同一事务的两个 4 KiB 扇区 |
| `0x264000–0x265FFF` | 8 KiB | 本固件设置预留 |
| `0x266000–0x267FFF` | 8 KiB | 扩展参数，当前首地址可读 `KDP1` |
| `0x268000–0x3FEFFF` | 1,628 KiB | 预留 |
| `0x3FF000–0x3FFFFF` | 4 KiB | 首次初始化完成标记 |

从 v1.0.3 起，首次正常开机会确认 JEDEC 为受支持的 4 MiB NOR，然后清理 `0x200000–0x3FFFFF` 的旧固件残留。没有本项目归属签名的区段会擦除并逐字节校验。已有本项目签名的 App 区和 CPS 日志保留，继续走原有掉电恢复。清理完成后才写入末扇区标记。中途断电时，下次开机检查并跳过已擦除的区段，全部完成后日常开机只校验完成标记。固件运行首次初始化，因此网页与官方 CPS 刷入后的行为一致。

旧版已提交的事务把事务头复制到上半片，校验旧日志里现成的扇区镜像，再补完原厂目标扇区。`0x0C4000` 的原日志只读，迁移标记在上半片。原厂 BL、原厂 CPS 和原厂数据地址继续按各自的映射工作。

`.app` 安装检查 FAP1 头、ABI、API、能力位、`0x20000280` RAM 地址、代码 CRC 和资源 CRC。整槽暂存、提交标记和读回成功后才发布，已提交的写操作在重启时通过暂存镜像恢复。页面按槽号列出、安装和删除，并回读整槽。网页收录 TonTo 的 79 个 K10 Pro App 原包。v1.0.4 有 59 个可安装。连接后，网页根据手台返回的能力位启用对应选项。原厂 GB2312 渲染由主程序提供。槽 45 当前保留，网页的普通 App 范围为 0–44。

v1.0.4 的共享配置回写使用 App 区原有事务。CW Mem Edit 在 `MENU` 确认后暂存修改，退出时更新 CW Mem 的配置块及资源 CRC。覆盖安装 CW Mem 时会载入原包内的默认配置。VFO Test 等 App 可在退出时调整当前 VFO 的频率、模式和频差，应用于运行中的 VFO，并沿用接收频段和仅信道模式限制。重新开机仍从原厂记录加载。

v1.0.5 修正侧键调用内置 APRS 信标时的 App 检查。使用官方 CPS 配置本机呼号、位置来源，以及当前信道的 APRS 发射频点。把对应的短按或长按动作设为「APRS 信标发射」，在主屏触发即可发送一次。消息编辑使用机身「发短信」或写频网页的「APRS 实时收发」。TonTo 的 APRS TX 仍需 App 发射接口。

## 构建和核验

```sh
cmake --preset K10ProAppsTx -B /tmp/k10-app-release
cmake --build /tmp/k10-app-release -j
cmake --preset K10ProApps -B /tmp/k10-app-replay -DENABLE_LTO=OFF -DENABLE_SPECTRUM=OFF
cmake --build /tmp/k10-app-replay -j
python -B ports/k10pro/replay_resident_apps.py \
  /tmp/k10-app-replay/f4hwn.k10pro.elf "$k10_nor" \
  "$k10_apps/SystemInfo.app" "$k10_apps/SWRadio.app" "$k10_apps/BroadcastFM.app"
```

回放读取实机整片备份的副本。它通过 USB CDC 帧安装原包并回读整槽，在 ARM 模型中执行 App 并退出，检查删除和会话中断，随后比较前半片。广播芯片应答、LCD 传输和按键由模型提供。主固件发布按 [BL 约定](BOOT-CONTRACT.md) 完成对应封包与实机验收。

加 `--api-apps "$k10_apps/CWMem.app" "$k10_apps/CWMemEdit.app" "$k10_apps/VfoTest.app"` 可回放共享配置提交、掉电恢复、缺失或重复目标、资源损坏以及 VFO 的频差和频率限制。

本次用 Arm GNU 14.2.1 验证。`K10ProApps` 的应用链接用量为 121,708 B，RAM 为 13,728 B。三个 TonTo 原包均通过安装、执行、退出和回读。App 提交后断电及恢复、删除和断连时，前 2 MiB 逐字节一致。官方 CPS 公共字段和机身 CH999 的读写、改名、逻辑删除通过回放。实机备份的 JEDEC `68 40 16` 与四波段切换通过真实 SPI2 指令回放。旧日志迁移通过 46 个完整或部分写入中断用例。原厂中文 BL 8.01.10 通过 USB 和 USART1 的 476 块升级及 PTT 重进回放。`K10ProSat` 链接占满 122,624 B 应用窗口，K1/K5 Fusion 也通过构建。

本地可以通过 `python -m http.server --directory pages` 查看工作台。发布由 [GitHub Pages workflow](../../.github/workflows/k10pro-pages.yml) 手动触发，入口配置正式 CPS 包的 HTTPS 地址和摘要。App 原包的来源和摘要记录于 [目录](../../pages/catalogue.json)。

网页 USB 安装支持中文 BL 8.01.10。发布流程把已发布且 SHA-256 校验一致的 CPS 包镜像到同一个 Pages 站点。浏览器再次检查 SHA-256、CPS 校验和及应用入口，再等待升级就绪帧。每个 256 B 页的会话号、块号和状态均由 BL 确认后才发送下一页。

App 工作台读槽位、安装和删除完成后关闭 USB 写频会话并撤下 DTR。官方 CPS 握手返回项目版本 `8.01.F4HWN`，正常会话按原厂窗口读取每块最多 128 B，信道写入继续走原厂记录校验与掉电日志。独立写频网页可识别该版本、读取配置和通过 USB 提交 APRS；官方 CPS 负责写频。APRS 的接收应答只表示设备已接受这次请求。

从 v1.0.2 起，USB 已配置时接受 DTR 为低的官方 CPS 客户端。Android CPS 使用原厂 K8 握手字段，版本字段为 `8.01.49`，机身仍显示项目版本。蓝牙模块通知晚于首帧时，校验正确的 HELLO 可建立会话。空闲 USB 或蓝牙连接允许 PTT，待处理的写频请求与原厂频段、调制及校准联锁仍生效。槽位读失败时，网页显示 JEDEC 与存储状态。

```sh
python -B ports/k10pro/replay_web_install.py "$k10_cps_package"
```

回放用网页代码生成 USB 升级帧，然后送入归档 BL 的真实 ARM 指令，检查应用读回、跳转向量和 BL 保留。浏览器选择端口和实机 USB 时序需机身验收。
