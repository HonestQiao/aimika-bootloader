# aimika-bootloader

> 让AI米卡成为AI时代第一快全功能的小小开发板

面向 CN2710 / PIC18F27Q10 的**通用引导块 UART bootloader**（威芯米 AI 米卡及同类板卡）：不绑定具体应用，遵守[应用固件编译规则](#41-应用固件编译规则)的任意应用固件都可通过它更新。首次用 MPLAB SNAP 烧入一次后，之后应用固件只需一条 Type-C 线即可更新，无需再接 SNAP。

- 引导块版本：**v1.0.0**
- 适用芯片：CN2710 / PIC18F27Q10
- 通信串口：EUSART1 @ RB7(TX) / RB6(RX)，115200 8N1（经 MCP2221 至 Type-C）
- 仓库：GitHub <https://github.com/HonestQiao/aimika-bootloader> ｜ Gitee <https://gitee.com/honestqiao/aimika-bootloader>

---

## 一、技术实现

### 1.1 设计目标与能力边界

- **一次烧入，长期串口更新**：引导块位于 `0x0000–0x07FF` 并启用 `WRTB=ON` 写保护，首次用 SNAP 烧入；之后应用固件通过 Type-C 串口整片更新，不触碰引导块与配置字。
- **只做引导与烧录**：负责复位后的启动横幅、250 ms 同步窗口、扇区擦写/回读/跳转；不实现应用业务，也不初始化 OLED 或传感器。
- **无上位机时直通应用**：上电后若 250 ms 内没有收到同步序列，自动跳转 `0x0800` 运行应用，正常使用无感知。
- **保留扇区**：应用区的 `0x1000–0x15FF` 预留给后续扩展，应用编译时排除、引导块与烧录工具擦写时统一跳过。

### 1.2 存储布局

| 区域 | 地址 | 说明 |
| --- | --- | --- |
| 引导块 | `0x0000–0x07FF` | 本仓库 bootloader，`WRTB=ON` 写保护 |
| 应用区 | `0x0800–0x01FFFF` | 应用固件，以 `-mcodeoffset=0x800` 编译 |
| 保留扇区 | `0x1000–0x15FF` | 应用不得占用；引导块与 `flash_app.py` 在烧录时统一跳过 |
| 配置字 | `0x300000–0x30000B` | 由 SNAP 烧 bootloader 时写入，串口更新不改动 |

CN2710 无中断向量表，硬件向量固定在 `0x0008` / `0x0018`。`src/vectors.s` 将两个向量重定向到 `0x0808` / `0x0818`，与应用的编译偏移对应。

### 1.3 启动流程

```text
上电 / 复位（0x0000）
        │
        ▼
 引导块初始化：关中断 → TMR6（256 µs 拍）→ EUSART1 115200 8N1
        │
        ▼
 串口输出启动横幅 "aimika_bootloader v1.0.0"（约 2.4 ms）
        │
        ▼
 250 ms 同步窗口（sync_wait）
   ├─ 收到 8 字节同步序列 → 回 ACK，进入烧录命令循环
   │      ├─ 01 PROGRAM_SECTOR → 擦除 + 写入 + 回读校验 → ACK / NAK+err
   │      ├─ 02 READ_SECTOR    → 回传 256 字节
   │      └─ 03 JUMP_APP       → ACK 后跳转 0x0800
   └─ 250 ms 超时 → jump_to_app → GOTO 0x0800 运行应用
```

同步序列为 `55 AA 42 4C 44 52 21 9A`。启动横幅用于确认板上运行的是引导块及其版本；它固定输出在同步窗口之前，不影响上位机握手（`flash_app.py` 握手前会清空接收缓冲）。

### 1.4 串口烧录协议

帧格式：

```text
STX(01)  CMD(1)  A32(4, 大端)  LEN(2, 大端)  DATA[LEN]  CRC16(2, 大端)
```

CRC16-CCITT-FALSE：初值 `FFFF`，多项式 `1021`，覆盖范围 `CMD..DATA`（不含 STX 与 CRC 本身）。

| 命令 | 参数 | 响应 |
| --- | --- | --- |
| `01` PROGRAM_SECTOR | 256 字节对齐地址 `>= 0x0800`，`LEN=256`，256 字节扇区数据 | `06` ACK / `15 err` NAK；保留区 `0x1000–0x15FF` 直接应答 ACK 不擦写；其余扇区擦写后表读回读校验 |
| `02` READ_SECTOR | 扇区起始地址，`LEN=0` | 回传 256 字节表读结果（无帧头、无 CRC） |
| `03` JUMP_APP | `LEN=0` | `06` ACK 后跳转 `0x0800` |

应答约定：

- `06`：ACK，命令成功；
- `15 xx`：NAK，`xx` 为原因码：
  - `01`：CRC16 校验失败；
  - `02`：命令不支持，或地址/长度等参数非法；
  - `01` / `02` / `03`（仅 PROGRAM_SECTOR）：分别表示 `SECRD` 失败、`SECER` 擦除失败、写入后回读校验不一致。

### 1.5 可靠性设计

- **写保护**：`WRTB=ON` 保护引导块自身，串口烧录只作用于应用区，不会把自己擦掉。
- **参数白名单**：PROGRAM_SECTOR 只接受 `>= 0x0800`、256 字节对齐、`LEN=256` 的请求；保留区请求只回 ACK、不执行擦写。
- **单扇区流程闭环**：`SECRD → SECER 擦除 → 填充 256 字节保持寄存器 → SECWR 写入 → TBLRD 逐字节回读校验`，任一步失败返回 NAK 与错误码，上位机可重试。
- **NVM 解锁严谨**：三组解锁序列（`BB 44` / `CC 33` / `DD 22`）按规格书 §14.1.2 连续执行，全程关中断。
- **NVMERR 处理**：按规格书 §14.1.4.4，大量 `0` 位编程时 SECWR 后 `NVMERR` 可能置位但数据仍正确，固件清除该位并以回读校验结果为准。
- **超时与溢出恢复**：接收每个字节有约 10 ms 超时，避免半帧卡死；帧未收全直接丢弃等待下一个 STX；接收溢出（OERR）自动重启 CREN 恢复。
- **跳转前清理**：等待 ACK 移位完成再关串口，关闭中断/TMR6/EUSART，并解锁 PPS，便于应用重新配置 USB / J6 串口映射。

### 1.6 资源占用

| 项目 | 占用 |
| --- | --- |
| 程序空间（Flash） | 1464 B（`0x5B8`）/ `0x20000`，当前代码末尾约 `0x15A9`，距保留区上限 `0x15FF` 余约 86 B |
| 数据空间（RAM） | 295 B（`0x127`）/ `0xD1F`，其中 `sector_buf` 占 256 B |
| 定时 | TMR6 256 µs 一拍，无中断轮询 |
| 版本号 | `src/bootloader.c` 的 `BOOT_VERSION`（编译脚本据此命名输出 hex） |

---

## 二、源码解析

### 2.1 目录结构

| 文件 | 用途 |
| --- | --- |
| `src/bootloader.c` `src/vectors.s` | bootloader 源码与中断向量重定向 |
| `firmware/aimika_bootloader_v1.0.0.hex` | 已编译的引导块固件（SNAP 烧录） |
| `build.sh` | 编译 bootloader 到 `firmware/aimika_bootloader_v<BOOT_VERSION>.hex`（版本取自 `src/bootloader.c` 的 `BOOT_VERSION`） |
| `build_app.sh` | 按统一规则编译应用：`./build_app.sh <源码目录\|main.c> [输出hex] [优化级别]` |
| `flash.sh` | SNAP 烧录引导块脚本（含二次复位） |
| `flash_app.py` | Type-C 串口烧录应用固件工具 |
| `examples/hello_oled/` | 最小 OLED 示例（`main.c`、`hello_oled_app.hex`；用上级 `./build_app.sh examples/hello_oled` 编译） |

### 2.2 bootloader源码

`bootloader` 源码位于 `src` 目录中。

#### 2.2.1 `bootloader.c`

##### 常量与配置字

| 宏 | 值 | 含义 |
| --- | --- | --- |
| `BOOT_VERSION` | `"1.0.0"` | 版本号，用于启动横幅与编译脚本输出命名 |
| `APP_START` | `0x0800` | 应用起始地址，PROGRAM_SECTOR 允许的最小地址 |
| `RESERVED_FIRST` / `RESERVED_LAST` | `0x1000` / `0x15FF` | 保留扇区范围，烧录时跳过 |
| `SECTOR_SIZE` | `256` | 扇区/单帧数据长度 |
| `SYNC_LEN` | `8` | 同步序列长度 |
| `STX` / `ACK` / `NAK` | `0x01` / `0x06` / `0x15` | 帧头与应答 |
| `CMD_PROG` / `CMD_READ` / `CMD_JUMP` | `0x01` / `0x02` / `0x03` | 命令码 |
| `SYNC_TICKS` | `976` | 976 × 256 µs ≈ 250 ms，同步窗口时长 |
| `BYTE_TICKS` | `40` | 40 × 256 µs ≈ 10 ms，单字节接收超时 |

`#pragma config` 关键位：`RSTOSC=HFINTOSC_64MHZ`、`MCLRE=EXTMCLR`、`LVP=ON`、`WRTB=ON`、`BOREN=ON`、`STVREN=ON`、`PPS1WAY=ON`、`WDTE=SWDTEN`。应用固件的配置字需与之一致（至少关键位一致）。

##### 时钟与节拍

- `tick_init()`：配置 TMR6 为 `64 MHz / 4 / 16 / 256 ≈ 3906 Hz`，即 256 µs 溢出一次，关闭中断。
- `tick_poll()`：主循环轮询 `PIR4.TMR6IF`，置位则清零并累加 `tick_256us`，作为所有超时的时基。
- 全程不开中断，`INTCON = 0`，避免 NVM 解锁序列被中断打断。

##### 串口

- `uart_init()`：RB7 输出（`RB7PPS=0x09` 映射 TX1）、RB6 输入（`RX1PPS=0x0E` 映射 RX1）；`SP1BRG=138` 在 64 MHz 下得 115200 8N1（`BRG16=1`、`BRGH=1`）。
- `uart_put()`：带超时保护等待 `TX1IF` 后写 `TX1REG`，防止异常时死等。
- `uart_puts()`：逐字节输出字符串，用于启动横幅 `\r\naimika_bootloader v1.0.0\r\n`（约 28 字节 ≈ 2.4 ms）。
- `uart_get(timeout_ticks, *b)`：轮询接收并处理 `OERR`（重启 CREN 清溢出），超时返回 0。

##### CRC16

- `crc16_byte(crc, b)`：逐字节计算 CRC16-CCITT-FALSE（初值 `0xFFFF`，多项式 `0x1021`），与上位机实现一致。

##### NVM 编程

| 函数 | 作用 | 解锁序列 |
| --- | --- | --- |
| `nvm_secrd(addr)` | 扇区读（`SECRD`） | `NVMCON2 = 0xBB, 0x44` |
| `nvm_erase(addr)` | 扇区擦除（`SECER`） | `NVMCON2 = 0xCC, 0x33` |
| `nvm_secwr(addr)` | 保持寄存器写入 Flash（`SECWR`） | `NVMCON2 = 0xDD, 0x22` |
| `nvm_program_sector(addr)` | 完整单扇区更新 | 依次调用以上三步 |

`nvm_program_sector()` 返回码：`0` 成功；`1` SECRD 失败；`2` 擦除失败；`3` 回读校验不一致。写入时先把 `TBLPTR` 指向扇区起始地址，再循环 `TABLAT = sector_buf[i]; TBLWT*+` 填充保持寄存器，最后 `SECWR` 并重新用 `TBLRD*+` 读回逐字节比对。

##### 跳转与握手

- `sync_wait()`：在 `SYNC_TICKS` 窗口内逐字节匹配 `sync_seq`，失配时若当前字节等于序列首字节则重置 `step=1`，支持流式容错；8 字节全中返回 1。
- `recv_byte()`：`uart_get(BYTE_TICKS, b)`，即单字节约 10 ms 超时。
- `jump_to_app()`：清 `INTCON`、`PIE3`、EUSART、TMR6 及中断标志，解锁 `PPSLOCK`（`55 AA` 后清 `PPSLOCKED`），清零 BSR 后 `GOTO 0x0800`。

##### `main()` 主流程

1. 关中断 → `tick_init()` → `uart_init()` → 输出启动横幅；
2. `sync_wait()` 失败（超时）直接 `jump_to_app()`；
3. 握手成功回 `ACK`，进入命令循环：
   - 等待 `STX`；随后依次接收 `cmd`、4 字节地址、2 字节长度并同步累积 CRC；
   - 若为合法 PROGRAM_SECTOR 则把后续 256 字节存入 `sector_buf` 并累积 CRC；其他命令按 `LEN` 消费数据并累积 CRC；
   - 收齐后读 2 字节 CRC 比对，不符回 `NAK 01`；
   - 校验通过后分发：保留区回 ACK；应用区执行 `nvm_program_sector()` 回 ACK 或 `NAK+err`；READ_SECTOR 表读回传 256 字节；JUMP_APP 等发送完成后跳转；其余回 `NAK 02`。

#### 2.2.2 `vectors.s`

CN2710 无中断向量表，硬件中断入口固定在字节地址 `0x0008`（高优先级）与 `0x0018`（低优先级）。应用以 `-mcodeoffset=0x800` 编译后，对应入口在 `0x0808` / `0x0818`。本文件用绝对代码段放置两条 `GOTO`：

```asm
ORG 0x0004      ; 字节地址 0x0008（XC8 的 ORG 以指令字为单位，delta=2）
GOTO 0x0808
ORG 0x000C      ; 字节地址 0x0018
GOTO 0x0818
```

应用侧的中断服务函数因此仍能正常响应。

### 2.3 应用示例

最小可烧录应用`examples/hello_oled/main.c`（约 280 行），用于验证串口烧录链路：

- 解锁 PPS → `detect_boot_mode()` → `uart_init()` → `i2c_init()`（RC3=SCL2、RC4=SDA2，400 kHz）→ `oled_init()`；
- OLED 为 SSD1309 128×64（I2C 地址 `0x3C`，复位 RC5 低脉冲），内置 5×7 点阵字模，显示两行文字 `AIMIKA BOOTLOADER` / `TYPE-C FLASH OK`，底部反显标签显示启动模式：`MODE BL`（经引导块启动）/ `MODE DIRECT`（直接启动）；
- `detect_boot_mode()` 与固件相同：用内联汇编表读 `0x0008` 并比对引导块向量签名 `04 EF 04 F0`，整段比对写在汇编里以避免 XC8 对 `TABLAT` 生成恒相等比较；
- `draw_badge()` 绘制反显标签（整段亮底 + 暗字，文字下移 1 行留顶部 1 px 亮边，水平居中）；
- 主循环监听串口：收到 `R` 或 `r` 执行 `asm("RESET")` 回到引导块，用于演示应用侧可选的 `RESET` 命令（应用不实现该命令时，按 AN1 同样可进入烧录）；
- 帧缓冲 `fb[8][128]` 位于 RAM，整页通过 `i2c_write()` 发给 OLED。

### 2.4 实现要点与踩坑

- **NVM 解锁必须连续**：每条解锁写指令之间不能有中断或其他访问，否则操作被忽略；固件全程关中断并直接顺序执行。
- **SECWR 后的 NVMERR 不能当失败**：全 0 编程时该位可能置 1 但数据仍正确，最终以表读回读为准（规格书 §14.1.4.4）。
- **跳转前要等发送完成**：JUMP_APP 需等 `TX1ST` 的 `TRMT` 置位后再关串口，否则 ACK 可能发不完整。
- **跳转前解锁 PPS**：`PPS1WAY=ON` 下应用若需重新映射 USB/J6 串口，必须由引导块先解锁。
- **时基不用中断**：TMR6 溢出仅置标志，由主循环轮询，避免中断干扰 NVM 解锁。
- **启动横幅不干扰握手**：横幅早于同步窗口输出，上位机在握手前先清空接收缓冲即可。
- **macOS 串口缓冲处理**：`reset_input_buffer()` 会破坏 MCP2221 通信，`flash_app.py` 改用非破坏性的 `drain()` 读空缓冲。
- **应用侧的 `RESET` 命令是可选的**：该命令不是协议帧。应用不实现它也能烧录——按一下 AN1 硬件复位键回到引导块即可（`flash_app.py` 默认方式）；若应用实现了该命令（收到 ASCII `RESET\r\n` 后执行 `asm("RESET")`），可用 `flash_app.py --reset` 由上位机先发送它触发软件复位，再在 250 ms 窗口内同步握手。

---

## 三、编译烧录

### 3.1 环境准备

需要 **MPLAB XC8 v4.00** 与 **PIC18F-Q_DFP 1.31.492**（随 MPLAB X 安装或单独下载）。

- 若 `xc8-cc` 不在 `PATH` 中，可用环境变量指定：`XC8=/path/to/xc8-cc`；
- 器件支持包 `PIC18F-Q_DFP` 会自动在 `~/.mchp_packs/Microchip/PIC18F-Q_DFP` 与 MPLAB X `packs` 目录中查找最新版本并传给 `-mdfp`；也可用 `DFP=/path/to/PIC18F-Q_DFP/1.31.492/xc8` 指定特定版本；
- Windows 可在「MPLAB XC8 Command Prompt」中使用以下命令行步骤。

### 3.2 编译引导块

```bash
./build.sh                       # 无参数编译当前 bootloader → firmware/aimika_bootloader_v1.0.0.hex
./build.sh /tmp/bl.hex           # 指定输出文件（可选）
./build.sh -h                    # 查看帮助
```

默认输出文件名中的版本号自动取自 `src/bootloader.c` 的 `BOOT_VERSION`。

### 3.3 编译应用

统一入口为 `./build_app.sh`，传目录时自动查找其中的 `main.c`（没有会报错提醒），并以 `main.c` 所在目录为编译基准：

```bash
./build_app.sh examples/hello_oled                    # 编译 OLED 示例（输出 examples/hello_oled/hello_oled_app.hex）；无参数运行显示帮助
./build_app.sh examples/hello_oled examples/hello_oled/hello_oled_app.hex   # 指定输出文件
./build_app.sh /path/to/app_src /tmp/app_src_app.hex -O2                       # 指定源码目录、输出与优化级别
```

按约定，输出默认放在 `main.c` 所在目录的 `<目录名>_app.hex`。编译约束与规则详见 [四、应用开发](#四应用开发)。

### 3.4 首次烧录引导块（需 SNAP）

接线：ICSP 接口 J4↔J5 1–5 顺序直连；板子先经 Type-C 上电，**SNAP 不供电**；SW2 拨上位 UART。

- macOS / Linux：

  ```bash
  ./flash.sh firmware/aimika_bootloader_v1.0.0.hex
  ```

  脚本自动查找本机 MPLAB IPE 的 `ipecmd.sh`，执行「读 ID → 烧录 → 再烧一次作为 SNAP 复位 → 读回校验」；若路径不同，设置环境变量 `IPE=/path/to/ipecmd.sh`。未检测到 SNAP 时脚本会在第一步直接提示并退出（退出码 9），不会空跑后续步骤。

- Windows：打开 **MPLAB X IPE**，器件选 `PIC18F27Q10`，编程器选 `SNAP`，导入本仓库的 `firmware/aimika_bootloader_v1.0.0.hex`，点击 **Program**；**完成后再点一次 Program**（作为 SNAP 复位），最后执行 **Verify**。读到的器件 ID 应为 `0x7100`。

> 首次烧录会整片擦除，应用区随后需用 `flash_app.py` 再烧一次。引导块本身受 `WRTB=ON` 保护，日常应用更新不会破坏它。

### 3.5 Type-C 串口烧录应用

前提：引导块已烧入；SW2 拨上位 UART；Type-C 供电；Python 已安装 `pyserial`（`pip install pyserial`）。

```bash
python3 flash_app.py --hex examples/hello_oled/hello_oled_app.hex   # 烧录示例（按提示按 AN1）
python3 flash_app.py --hex /path/to/custom_app.hex      # 指定应用 hex
python3 flash_app.py --port COM3 --hex custom_app.hex   # Windows 指定串口号
python3 flash_app.py --reset --hex custom_app.hex       # 应用已实现 RESET 命令时
```

macOS 串口通常为 `/dev/cu.usbmodem14201`，Windows 为设备管理器中 MCP2221 对应的 `COMx`（脚本默认 `/dev/cu.usbmodem14201`）。不带参数运行 `flash_app.py` 会显示帮助，默认 hex 自动取 `examples/hello_oled/hello_oled_app.hex`。

工具流程：脚本循环发送 8 字节同步序列并提示用户按 AN1 复位键（60 秒内有效），命中引导块 250 ms 同步窗口后握手 → 逐扇区发送 `0x0800` 起的 256 字节编程帧并表读回读校验 → 发送跳转命令运行应用。整片应用约 18 秒完成。`RESET` 命令为可选项：不实现也能用 AN1 方式烧录；若应用已明确实现，可加 `--reset` 改为发送 ASCII `RESET` 重启。

### 3.6 启动验证

引导块与示例应用都烧好后，用下面三步确认整条链路正常：

1. **引导块串口横幅**：让板子复位（按 AN1 或重新上电），串口（115200 8N1）应立刻输出一行：

   ```
   aimika_bootloader v1.0.0
   ```

   横幅来自引导块 `main()` 在 `uart_init()` 之后、进入 250 ms 同步窗口之前调用的 `uart_puts()`；窗口内没有收到同步序列时引导块超时跳转 `0x0800` 运行应用。若串口没有输出：确认 SW2 已拨上位 UART、端口与波特率正确、驱动正常（Linux/macOS 可先 `ls /dev/cu.*` 或 `ls /dev/ttyUSB*` 确认设备）。

2. **应用界面与启动模式**：`hello_oled_app.hex` 运行后，OLED 显示 `AIMIKA BOOTLOADER`、`TYPE-C FLASH OK`，底部反显标签为 **`MODE BL`**：

   ![hello_oled 经引导块启动时的界面](docs/hello_oled_bl.png)

   `MODE BL` 是示例通过表读比对 `0x0008` 处的引导块向量签名（`04 EF 04 F0`，即 `GOTO 0x0808`）得出的结论，说明本次确实经引导块引导启动；若显示 `MODE DIRECT`，说明应用并非经引导块启动（例如未加 `-mcodeoffset=0x800` 编译后由 SNAP 直接运行），串口烧录链路未生效。

3. **复位回环**：用串口终端（115200 8N1）向示例发送字符 `R`，示例执行 `RESET` 回到引导块，串口再次输出 `aimika_bootloader v1.0.0` 横幅，约 250 ms 后重新进入示例界面且仍显示 `MODE BL`——说明 `RESET → 同步窗口 → 跳转应用` 闭环正常。

### 3.7 脚本参数一览

四个脚本的全部参数、环境变量与默认行为如下（无参数时，`build.sh` 编译当前项目，其余三个显示帮助并以退出码 1 结束）。

#### `build.sh` — 编译引导块

| 参数 / 变量 | 说明 |
| --- | --- |
| `./build.sh` | 无参数：编译当前 bootloader → `firmware/aimika_bootloader_v<BOOT_VERSION>.hex` |
| `./build.sh <输出hex路径>` | 指定输出文件 |
| `-h`, `--help` | 显示帮助并退出（0） |
| `XC8`（环境变量） | `xc8-cc` 路径，默认取 `PATH` 中的 `xc8-cc` |
| `DFP`（环境变量） | `PIC18F-Q_DFP/<版本>/xc8` 路径，默认自动查找本机最新版本 |
| 版本号 | 自动取自 `src/bootloader.c` 的 `BOOT_VERSION`，用于默认输出文件名 |
| 失败退出码 | 版本解析失败、找不到 XC8/DFP 等为 1 |

#### `build_app.sh` — 编译应用固件

| 参数 / 变量 | 说明 |
| --- | --- |
| `./build_app.sh` | 无参数：显示帮助并退出（1） |
| `<源码目录>` | 自动查找该目录下 `main.c`（没有则报错退出 1），以该目录为编译基准 |
| `<main.c>` | 直接指定 `main.c` 路径，以所在目录为编译基准 |
| `[输出hex路径]` | 可选，默认 `<main.c 所在目录>/<目录名>_app.hex`；相对路径相对当前工作目录 |
| `[优化级别]` | 可选，默认 `-O0`，可传 `-O2`、`-Os` 等 |
| `-h`, `--help` | 显示帮助并退出（0） |
| `XC8` / `DFP`（环境变量） | 含义同 `build.sh` |
| 固定编译选项 | `-mcpu=18F27Q10 -mcodeoffset=0x800 -mrom=0x0800-0x0FFF,0x1600-0x1FFFF -I<源码目录>` |
| 失败退出码 | 路径不存在、找不到 `main.c`、找不到 XC8/DFP 等为 1 |

#### `flash.sh` — SNAP 烧录引导块

| 参数 / 变量 | 说明 |
| --- | --- |
| `./flash.sh` | 无参数：显示帮助并退出（1） |
| `<hex路径>` | 必填；相对或绝对路径均可（脚本自动转绝对路径） |
| `-h`, `--help` | 显示帮助并退出（0） |
| `IPE`（环境变量） | `ipecmd.sh` 路径，默认自动取 MPLAB X 最新版本 |
| 执行流程 | 读器件 ID → 烧录 → 再烧一次（SNAP 复位）→ 读回校验 |
| 失败退出码 | 找不到 hex / IPE 为 1；未检测到 SNAP 为 9；某步 ipecmd 失败为该步返回码 |

#### `flash_app.py` — Type-C 串口烧录应用

| 参数 / 变量 | 说明 |
| --- | --- |
| `python3 flash_app.py` | 无参数：显示帮助并退出（1） |
| `--hex PATH` | 应用 hex 路径。默认：bootloader 仓库为 `examples/hello_oled/hello_oled_app.hex`；firmware 仓库为 `firmware/` 下最新的 `aimika_bridge_v*_app.hex` |
| `--port DEV` | 串口设备，默认 `/dev/cu.usbmodem14201`；Windows 传 `COMx` |
| `--baud N` | 波特率，默认 `115200` |
| `--reset` | 应用已明确实现 `RESET` 命令时使用：发送 ASCII `RESET` 触发重启；默认等待按 AN1 复位键进入 |
| `--an1-timeout N` | 等待按 AN1 复位键的秒数，默认 `60` |
| `-h`, `--help` | 显示帮助并退出（0） |
| 依赖 | Python 3 + `pyserial` |
| 失败退出码 | 找不到 hex 或 hex 中没有应用区数据为 2；握手失败 / 烧录失败为 1 |

> `flash.sh` 帮助中的示例自动选取 `firmware/` 下最新的引导块 hex；`flash_app.py` 会把 hex 中位于保留扇区 `0x1000–0x15FF` 的数据自动跳过。

### 3.8 Windows 命令行手动编译

在「MPLAB XC8 Command Prompt」中进入仓库目录执行：

```bat
xc8-cc -mcpu=18F27Q10 -Os src/bootloader.c src/vectors.s -o firmware/aimika_bootloader_v1.0.0.hex
cd examples\hello_oled
xc8-cc -mcpu=18F27Q10 -O0 -mcodeoffset=0x800 -mrom=0x0800-0x0FFF,0x1600-0x1FFFF main.c -o hello_oled_app.hex
```

若提示找不到器件支持包，加上 `-mdfp="C:\Program Files\Microchip\xc8\v4.00\dat\pic18f-q_dfp\1.31.492\xc8"`（按实际安装路径调整）。

MPLAB X IDE 方式：File → Open Project 新建项目，Device 选 `PIC18F27Q10`，Compiler 选 `XC8`；把 `src/bootloader.c` 与 `src/vectors.s` 加入 Source Files，Project Properties → XC8 Compiler → Optimization level 设为 `-Os`，编译即可。编译 OLED 示例时只加入 `examples/hello_oled/main.c`，并在 Project Properties → XC8 Compiler → Additional options 中加入 `-mcodeoffset=0x800 -mrom=0x0800-0x0FFF,0x1600-0x1FFFF`，优化级别用 `-O0`。

### 3.9 产物校验

当前交付产物：

| 文件 | md5 |
| --- | --- |
| `firmware/aimika_bootloader_v1.0.0.hex` | `6fe7a22f4e4de4a563bd2bf967b80855` |
| `examples/hello_oled/hello_oled_app.hex` | `873591afef716931bf92e61185ff1b3b` |

应用 hex 交付前自检项：map 文件中 `0x0000–0x07FF` 为空；hex 最早程序记录地址 `>= 0x0800`，且不含 `0x1000–0x15FF` 的程序记录；`CONFIG4`（`0x300006..7`）为 `FF FD`。

---

## 四、应用开发

### 4.1 应用固件编译规则

要有能力经串口烧录，应用源码必须遵守以下规则：

1. **编译选项**：统一使用 `-mcodeoffset=0x800 -mrom=0x0800-0x0FFF,0x1600-0x1FFFF`，可直接运行 `./build_app.sh <源码目录|main.c> [输出hex] [优化级别]`：传目录时自动查找其中的 `main.c`（没有会报错提醒），并以 `main.c` 所在目录为编译基准（工作目录与 `-I`），确保 `#include "xxx.h"` 等相对引用正常；输出默认放在 `main.c` 所在目录的 `<目录名>_app.hex`（如 `examples/hello_oled/hello_oled_app.hex`）。`-mcodeoffset=0x800` 使复位/中断入口位于 `0x0800 / 0x0808 / 0x0818`；`-mrom` 让链接器排除保留扇区 `0x1000–0x15FF`，对任意大小的应用均适用。不得用 `__at()` 或绝对 `psect` 占用 `0x0000–0x07FF`。
2. **配置字**：与引导块保持一致，关键位 `LVP=ON`、`WRTB=ON`、`MCLRE=EXTMCLR`、`RSTOSC=HFINTOSC_64MHZ`，完整取值见 `src/bootloader.c` 顶部。
3. **串口与复位**：EUSART1 @ RB7(TX)/RB6(RX)，115200 8N1；回到 `0x0000` 随时可按 AN1 硬件复位键完成，应用无需实现 `RESET` 命令。`RESET` 命令为可选项：若实现（收到 ASCII `RESET` 后执行 `asm("RESET")`），可配合 `flash_app.py --reset` 免按键进入烧录；若运行时改过波特率，复位前需切回 115200。
4. **交付自检**：map 文件中 `0x0000–0x07FF` 为空；hex 最早程序记录地址 `>= 0x0800`，且不含 `0x1000–0x15FF` 的程序记录；`CONFIG4`（`0x300006..7`）为 `FF FD`。
5. **内联汇编表读要保存/恢复 `TBLPTR`**：若应用用 `TBLRD` 直接读 Flash（例如比对 `0x0008` 的引导块签名），返回前必须恢复 `TBLPTRU/TBLPTRH/TBLPTRL`。XC8 会把本工程的小常量表放进 `0x1600` 起的 `smallconst`，运行时只改写 `TBLPTRL`、沿用 `TBLPTRH` 基址；被内联汇编改掉后，后续字符串、字模、OLED 初始化序列都会读错（表现为花屏或只有几条横条）。`examples/hello_oled/main.c` 的 `detect_boot_mode()` 已按此处理。

> `build_app.sh` 以单个 `main.c` 为编译单元（配合 `-I` 找头文件）；多文件项目可采用 `#include "xxx.c"` / `.inc` 方式合并，或按上述选项自行调用 `xc8-cc`。

### 4.2 最小应用示例

`examples/hello_oled/` 是遵循上述规则的最短示例：上电后 OLED 显示 `AIMIKA BOOTLOADER`、`TYPE-C FLASH OK` 两行文字，底部反显标签显示启动模式（经引导块启动为 `MODE BL`，直接启动为 `MODE DIRECT`）；串口发送字符 `R`（或 `r`）即执行 `RESET` 回到引导块，可直接用来验证串口烧录链路。

验证步骤：

```bash
./build_app.sh examples/hello_oled                       # 重新编译（可选，仓库已带 hex）
python3 flash_app.py --hex examples/hello_oled/hello_oled_app.hex
```

烧录完成后板子自动运行示例，OLED 应显示上述两行文字与 `MODE BL` 标签；随后用串口终端（115200 8N1）发送 `R`，会看到引导块横幅 `aimika_bootloader v1.0.0`，250 ms 后重新回到示例界面——说明 `RESET → 握手窗口 → 跳转应用` 整条链路正常。分步说明见 [3.6 启动验证](#36-启动验证)。

### 4.3 把现有项目接入引导块

1. **改编译选项**：确保使用 `-mcodeoffset=0x800`，并排除 `0x0000–0x07FF` 与保留区 `0x1000–0x15FF`（推荐直接用 `./build_app.sh <源码目录>`，或按第 4.1 节自行配置）。
2. **同步配置字**：复制 `src/bootloader.c` 顶部的 `#pragma config`（至少保证 `LVP`、`WRTB`、`MCLRE`、`RSTOSC` 一致）。
3. **（可选）实现 `RESET` 命令**：不实现也可正常烧录——按 AN1 硬件复位键即进入引导块。若希望免按键进入，可在应用串口命令解析中加入对 ASCII `RESET` 的识别，执行 `asm("RESET")`，随后用 `flash_app.py --reset` 烧录；若应用运行中改过波特率，复位前切回 115200。
4. **检查产物**：按 3.9 节自检 map/hex（`0x0000–0x07FF` 为空、首地址 `>= 0x0800`、无 `0x1000–0x15FF` 记录、`CONFIG4 = FF FD`）。
5. **上板验证**：`python3 flash_app.py --hex <你的 hex>`，按提示按一下 AN1 完成烧录；成功后复位，确认引导块横幅与 250 ms 窗口不影响应用启动。若已实现 `RESET` 命令，可再用 `--reset` 验证免按键进入烧录流程。

### 4.4 烧录 firmware 的 `_app.hex` 作为应用

本仓库引导块可直接引导 [aimika_bridge 固件](https://github.com/HonestQiao/aimika_bridge-firmware) 的串口版应用 `firmware/aimika_bridge_v1.2.0_app.hex`（其本身即以 `-mcodeoffset=0x800` 编译）：

```bash
# 在 bootloader 仓库，指定固件仓库里的 _app.hex
python3 flash_app.py --hex ../firmware/firmware/aimika_bridge_v1.2.0_app.hex

# 或在 firmware 仓库（flash_app.py 自动选取 firmware/ 下最新 aimika_bridge_v*_app.hex）
cd ../firmware && python3 flash_app.py
```

- 固件的 SNAP 版 `aimika_bridge_v1.2.0.hex` 从 `0x0000` 起，不是应用区 hex，不能经串口烧录（`flash_app.py` 会提示 hex 中没有应用区数据）。
- 经引导块启动的固件会在主界面顶栏版本号左侧显示 `BL` 标记；直接由 SNAP 烧录启动（无引导块）时不显示。
- 两边固件与工具对保留扇区 `0x1000–0x15FF` 的处理一致，均自动跳过。

### 4.5 自定义上位机/烧录工具要点

协议细节见 [1.4 串口烧录协议](#14-串口烧录协议)，实现工具时注意：

- **进入引导块**：复位后在 250 ms 窗口内持续发送 8 字节同步序列，直到收到 `ACK`。复位可由用户按 AN1（`flash_app.py` 默认方式：循环发送同步序列，按住等待用户按 AN1，最长 60 秒），或由应用在收到 ASCII `RESET\r\n` 后执行 `asm("RESET")`（`flash_app.py --reset`）。
- **先清缓冲**：板子复位后会先输出约 28 字节启动横幅，握手前应读空接收缓冲，且 macOS 上不要用 `reset_input_buffer()`（会破坏 MCP2221 通信），应循环读取丢弃。
- **字节间隔**：引导块单字节接收超时约 10 ms，发送帧时应连续写完整帧，避免字节间停顿超时。
- **CRC 范围**：CRC16-CCITT-FALSE 覆盖 `CMD + A32 + LEN + DATA`，高字节在前；错帧回 `15 01`。
- **编程重试**：PROGRAM_SECTOR 按扇区幂等（先擦后写再回读），失败可重发同一帧；`flash_app.py` 每扇区最多重试 3 次。
- **READ_SECTOR**：请求后直接读取 256 字节原始数据，没有帧头/CRC，需按固定长度读满。
- **JUMP_APP**：收到 `ACK` 后应用启动；之后若要再次烧录，需重新走 `复位 → 同步` 流程（按 AN1 复位键，或应用实现了 `RESET` 命令时由上位机先发 ASCII `RESET\r\n`）。
- **保留区**：上位机应按扇区跳过 `0x1000–0x15FF`，不发送该区间数据（即使发送，引导块也只回 ACK 不擦写）。

### 4.6 常见问题与排错

| 现象 | 可能原因与处理 |
| --- | --- |
| 串口找不到设备 / 收不到启动横幅 | 检查 Type-C 线是否支持数据、MCP2221 驱动是否安装、SW2 是否拨上位 UART；按 AN1 复位后再观察；确认 115200 8N1 |
| `flash_app.py` 提示等待 AN1 超时 | 60 秒内未检测到复位握手：检查板子是否连接、SW2 是否拨上位 UART、引导块是否烧入；确认已按一下 AN1。若应用实现了 `RESET` 命令，可改用 `--reset` |
| `flash_app.py --reset` 提示“进入 bootloader 失败” | 应用未实现 `RESET` 命令时会出现：去掉 `--reset`（默认等待按 AN1），并检查 SW2 是否拨上位 UART |
| 烧录到某扇区多次失败 | 检查供电与线缆稳定性；确认 hex 本身合法；观察返回的 NAK 原因码（`15 02` 多为地址未 256 对齐或 `< 0x0800`） |
| 烧录返回 `15 03` | 写入后回读校验不一致，偶发可重试；更换 hex/检查是否在保留区或地址越界；仍失败可用 SNAP 重新整片烧录 |
| `flash_app.py` 报“hex 中没有应用区数据” | 传入的是从 `0x0000` 起的 SNAP 版 hex（如 `aimika_bridge_v1.2.0.hex`），需改用 `_app.hex` 或自行用 `build_app.sh` 编译 |
| 烧录成功但应用不运行 / OLED 不亮 | 首次 SNAP 烧引导块会整片擦除应用区，需再用 `flash_app.py` 烧应用；检查应用是否满足 4.1 编译规则与配置字 |
| OLED 花屏或只有几条横条 | 检查应用是否用内联 `TBLRD` 改了 `TBLPTR` 却未恢复（见 4.1 第 5 条）；可先烧仓库自带 `hello_oled_app.hex` 对照确认 |
| firmware 主界面不显示 `BL` | 直接启动（SNAP 版）本来就不显示；经引导块启动的 `_app.hex` 才显示 `BL`。若经引导块仍不显示，确认烧的是 `_app.hex` 且引导块已写入 |
| `flash.sh` 报 `Programmer not found.` | 未检测到 MPLAB SNAP：检查 SNAP USB 连接/驱动；脚本会以退出码 9 立即终止 |
| 编译报 `error: (2103) no device-support files specified` | 未找到器件支持包：确认已安装 `PIC18F-Q_DFP`，或设置 `DFP=/path/to/PIC18F-Q_DFP/<版本>/xc8` |

---

## 相关链接

### aimika-bootloader 仓库（本仓库）

- GitHub：<https://github.com/HonestQiao/aimika-bootloader>
- Gitee：<https://gitee.com/honestqiao/aimika-bootloader>
- 说明：通用引导块 v1.0.0（`aimika_bootloader_v1.0.0.hex`，SNAP 首次烧录，之后可经 Type-C 串口更新应用）

### aimika_bridge-firmware 仓库

- GitHub：<https://github.com/HonestQiao/aimika_bridge-firmware>
- Gitee：<https://gitee.com/honestqiao/aimika_bridge-firmware>
- 说明：固件 v1.2.0，协议 1；含 SNAP 版 `aimika_bridge_v1.2.0.hex` 与串口版 `aimika_bridge_v1.2.0_app.hex`

### aimika_bridge-sdk 仓库

- GitHub：<https://github.com/HonestQiao/aimika_bridge-sdk>
- Gitee：<https://gitee.com/honestqiao/aimika_bridge-sdk>
- 说明：Python SDK 与命令行工具，当前版本 1.2.0（含 MCP 服务器与 Skill）

### aimika_bridge-docs 仓库

- GitHub：<https://github.com/HonestQiao/aimika_bridge-docs>
- Gitee：<https://gitee.com/honestqiao/aimika_bridge-docs>
- 说明：19 篇使用文档与配套示例代码，入口 `README.md`，重点看 `02-flashing.md`、`03-cli.md`、`04-sdk-quickstart.md`

### aimika-flasher 仓库

- GitHub：<https://github.com/HonestQiao/aimika-flasher>
- Gitee：<https://gitee.com/honestqiao/aimika-flasher>
- 说明：Electron 图形化烧录工具 v1.0.0，支持 Windows / macOS / Linux，兼容 MPLAB SNAP 与 Type-C 串口烧录

### 其他资料

- 实践分享帖：<https://forum.eepw.com.cn/thread/402951/1>
