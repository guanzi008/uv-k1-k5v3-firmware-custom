# K10 Pro 产品硬件约定

本适配以用户指定的 **K10 Pro 同板共存硬件**为目标。2026-12-01，用户在本次适配中再次明确 BK1080 与 Si4732 共存，要求交付一份固件，并沿用原厂 CPS 升级流程。不得把旧构建脚本的互斥开关解释成已确认的两种 PCB，也不得要求用户在两个固件之间选择功能。

## 依据和职责

固定硬件基线为 [uv-k10pro-firmware@ebbd2104](https://github.com/guanzi008/uv-k10pro-firmware/tree/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f)。其中 [2026-11-26 器件记录](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/evidence/owner-hardware-20261126.json)记录 Si4732，[2026-11-27 补充](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/evidence/owner-hardware-20261127.json)记录 BK1080 的普通 FM 职责。当时的历史记录将共存关系留作未定；本轮用户已明确本机同板共存。该确认用于本产品目标，不改写旧记录为新增实测。

| 部件 | K10 连接与职责 | 软件依据 |
| --- | --- | --- |
| PY32F071 | 128 KiB Flash、16 KiB RAM；应用从 `0x08002000` 开始 | V7 startup、linker、verify_image |
| BK4829 | PF5/PF6/PF9，主对讲 RF；共用音频经 REG33 与 PA6 控制 | `v7/board/bk4829.c`、`receive_board.h` |
| BK1080 | PB8/PB9；器件字节 `0x80`；普通 FM 调谐、预置和搜台 | `v7/board/bk1080.c`、`v7/docs/BK1080广播接收.md` |
| Si4732 | PB8/PB9；7 位地址 `0x11`；FM 频谱、LW/MW/SW、AM/LSB/USB | `v7/third_party/k10pro/firmware/src/si4732.c`、`v7/board/broadcast.c` |
| 外置资源 | 25Q32、K10 原厂信道/台表布局，V6 主字库，原厂 ZK 备份 | `resources/manifest.json`、V7 settings/channel/radio records |
| PB7 / PTT | PB7 关机检测触发前台系统复位；PC13 为低有效 PTT | V7 power-switch 与驻留 BL 分析，见下方升级约定 |

两个广播驱动使用不同的器件地址，共用已恢复的 PB8/PB9 总线。不得复制 K1/K5 的总线脚位、GPIO 初始化、设置地址或 overlay 分配器。未恢复的芯片复位/供电脚不能猜测；使用现有芯片命令和 K10 音频路由。

## 一份固件的接收路径

默认 `combined` 把两个驱动同时编译：普通 FM 使用 BK1080；Si4732 保留多波段和单边带功能及 FM 频谱。广播仲裁层负责停用上一音源并确认完成，再启动目标芯片；失败必须维持静音并上报错误。搜台、取消、来话抢占和恢复依据实际后端调用，不能让两个条件编译分支混用状态。

单芯片配置仅保留作驱动回归诊断，不能作为本产品的两种交付板型。最终 CPS 产物来自 `combined/ft8-aprs`。主对讲、信道目录、音频工具继续走 K10 原生资源与接口。

## 原厂升级入口

用户要求的流程是：**关机 → 按住 PTT 开机 → 进入驻留 BL → 原厂 CPS 升级**。PB7 的意义是确保应用关机后经系统复位重新进入 BL，不依赖拆机操作。必须保留 SysTick 消抖、前台停止 PA/采集后 SYSRESETREQ，以及 BL 对 PTT 的处理；详见 [BOOT-CONTRACT.md](../BOOT-CONTRACT.md)。

升级文件是原厂 CPS 格式，程序内部标识 `K10F4P6`，容器标识 `8.01.F4P6`。前者标明自定义项目，后者保留已知中文 BL 的 `8.01` 协议家族并明确 `F4P6` 后缀。格式检查、模拟回放和实机升级分别记录；不得将离线检查写成已完成实机验收。
