/* ============================================================================
 * bootloader.c — CN2710 引导块 UART bootloader（Type-C 烧录应用固件）
 *
 * 布局：0x0000-0x07FF 引导块（WRTB=ON 写保护），0x0800-0x01FFFF 应用区。
 * 串口：EUSART1 @ RB7(TX)/RB6(RX)，115200 8N1，经 MCP2221 到 Type-C。
 * 启动：复位后串口输出一行 "aimika_bootloader v<BOOT_VERSION>" 横幅，
 *       再进入 250 ms 同步窗口；收到 8 字节同步序列则驻留烧录，否则跳 0x0800。
 *
 * 帧格式：STX(01) CMD A32(4,BE) LEN(2,BE) DATA[LEN] CRC16(2,BE)
 *   CRC16-CCITT-FALSE，初值 FFFF，多项式 1021，覆盖 CMD..DATA。
 *   CMD=01 PROGRAM_SECTOR：A32 为 256 字节对齐的应用区扇区起始地址，
 *       LEN 必须为 256；执行 SECRD→SECER→保持寄存器填充→SECWR→表读回读校验。
 *   CMD=02 READ_SECTOR：A32 为扇区起始地址，LEN=0；回传 256 字节表读结果。
 *   CMD=03 JUMP_APP：跳转 0x0800 运行应用。
 *   响应：06=ACK，15 err=NAK。
 * ==========================================================================*/
#include <xc.h>
#include <stdint.h>

#pragma config FEXTOSC = OFF
#pragma config RSTOSC  = HFINTOSC_64MHZ
#pragma config CLKOUTEN = OFF
#pragma config CSWEN   = ON
#pragma config FCMEN   = OFF
#pragma config MCLRE   = EXTMCLR
#pragma config PWRTE   = OFF
#pragma config WDTE    = SWDTEN
#pragma config WDTCPS  = WDTCPS_11
#pragma config WDTCWS  = WDTCWS_6
#pragma config WDTCCS  = LFINTOSC
#pragma config LPBOREN = OFF
#pragma config BOREN   = ON
#pragma config BORV    = VBOR_245
#pragma config ZCD     = OFF
#pragma config PPS1WAY = ON
#pragma config STVREN  = ON
#pragma config LVP     = ON
#pragma config WRTB    = ON

#define _XTAL_FREQ 64000000UL

#define BOOT_VERSION    "1.0.0"
#define APP_START       0x0800ul
#define RESERVED_FIRST  0x1000ul            /* 保留区：应用不得占用，烧录时跳过 */
#define RESERVED_LAST   0x15FFul
#define SECTOR_SIZE   256u
#define SYNC_LEN      8u
#define STX           0x01u
#define ACK           0x06u
#define NAK           0x15u
#define CMD_PROG      0x01u
#define CMD_READ      0x02u
#define CMD_JUMP      0x03u
#define SYNC_TICKS    976u                 /* 976 * 256us ≈ 250ms */
#define BYTE_TICKS    40u                  /* 40 * 256us ≈ 10ms/字节 */

static const uint8_t sync_seq[SYNC_LEN] = {
    0x55u, 0xAAu, 0x42u, 0x4Cu, 0x44u, 0x52u, 0x21u, 0x9Au
};
static uint8_t sector_buf[SECTOR_SIZE];
static volatile uint16_t tick_256us;

/* TMR6 = 64MHz/4/16/(255+1) ≈ 3906Hz，即 256us 一拍，不开中断 */
static void tick_init(void)
{
    T6CLKCON = 0x01;
    T6HLT    = 0x00;
    T6RST    = 0x00;
    T6PR     = 255u;
    T6CON    = 0x40;
    PIR4bits.TMR6IF = 0;
    T6CONbits.TMR6ON = 1;
}

static void tick_poll(void)
{
    if (PIR4bits.TMR6IF) {
        PIR4bits.TMR6IF = 0;
        tick_256us++;
    }
}

static void uart_init(void)
{
    ANSELBbits.ANSELB7 = 0;
    TRISBbits.TRISB7   = 0;
    RB7PPS = 0x09;                          /* RB7 → TX1 */
    ANSELBbits.ANSELB6 = 0;
    TRISBbits.TRISB6   = 1;
    RX1PPS = 0x0E;                          /* RB6 → RX1 */
    SP1BRGH = 0;
    SP1BRGL = 138u;                         /* 64MHz/(4*115200)-1 */
    BAUD1CON = 0x08;                        /* BRG16=1 */
    TX1STA = 0x24;                          /* TXEN=1, BRGH=1 */
    RC1STA = 0x90;                          /* SPEN=1, CREN=1 */
}

static void uart_put(uint8_t b)
{
    uint16_t guard = 60000u;
    while (!PIR3bits.TX1IF && --guard) { }
    TX1REG = b;
}

/* 启动横幅：复位进入引导块后经 Type-C 串口输出一行名称+版本号，
 * 便于确认当前运行的是引导块。约 28 字节 @115200 ≈ 2.4ms，早于 250ms 同步窗口。 */
static void uart_puts(const char *s)
{
    while (*s) uart_put((uint8_t)*s++);
}

static uint8_t uart_get(uint16_t timeout_ticks, uint8_t *b)
{
    uint16_t t0 = tick_256us;
    for (;;) {
        tick_poll();
        if (PIR3bits.RC1IF) {
            if (RC1STAbits.OERR) {
                RC1STAbits.CREN = 0;
                RC1STAbits.CREN = 1;
            }
            *b = RC1REG;
            return 1;
        }
        if ((uint16_t)(tick_256us - t0) >= timeout_ticks) return 0;
    }
}

static uint16_t crc16_byte(uint16_t crc, uint8_t b)
{
    uint8_t i;
    crc ^= (uint16_t)b << 8;
    for (i = 0u; i < 8u; i++) {
        if (crc & 0x8000u) crc = (uint16_t)((crc << 1) ^ 0x1021u);
        else               crc = (uint16_t)(crc << 1);
    }
    return crc;
}

/* 以下 NVM 解锁序列严格按规格书 §14.1.2 的 4 条指令连续执行；全程关中断 */
static uint8_t nvm_secrd(uint32_t addr)
{
    NVMADRU = (uint8_t)(addr >> 16);
    NVMADRH = (uint8_t)(addr >> 8);
    NVMADRL = (uint8_t)addr;
    NVMCON0bits.NVMEN = 1;
    NVMCON0bits.NVMERR = 0;
    NVMCON2 = 0xBBu;
    NVMCON2 = 0x44u;
    NVMCON1bits.SECRD = 1;
    return NVMCON0bits.NVMERR;
}

static uint8_t nvm_erase(uint32_t addr)
{
    NVMADRU = (uint8_t)(addr >> 16);
    NVMADRH = (uint8_t)(addr >> 8);
    NVMADRL = (uint8_t)addr;
    NVMCON0bits.NVMEN = 1;
    NVMCON0bits.NVMERR = 0;
    NVMCON2 = 0xCCu;
    NVMCON2 = 0x33u;
    NVMCON1bits.SECER = 1;
    return NVMCON0bits.NVMERR;
}

static uint8_t nvm_secwr(uint32_t addr)
{
    NVMADRU = (uint8_t)(addr >> 16);
    NVMADRH = (uint8_t)(addr >> 8);
    NVMADRL = (uint8_t)addr;
    NVMCON0bits.NVMEN = 1;
    NVMCON0bits.NVMERR = 0;
    NVMCON2 = 0xDDu;
    NVMCON2 = 0x22u;
    NVMCON1bits.SECWR = 1;
    return NVMCON0bits.NVMERR;
}

static uint8_t nvm_program_sector(uint32_t addr)
{
    uint16_t i;
    uint8_t  err;

    err = nvm_secrd(addr);
    if (err) return 1u;
    err = nvm_erase(addr);
    if (err) return 2u;

    TBLPTRU = (uint8_t)(addr >> 16);
    TBLPTRH = (uint8_t)(addr >> 8);
    TBLPTRL = (uint8_t)addr;
    for (i = 0u; i < SECTOR_SIZE; i++) {
        TABLAT = sector_buf[i];
        asm("TBLWT*+");
    }
    /* NVMERR 在大量 0 位编程时可能被置 1，但数据仍正确写入（规格书 §14.1.4.4
     * 要求据此验证存储单元）；最终以表读回读校验为准。 */
    (void)nvm_secwr(addr);
    NVMCON0bits.NVMERR = 0;

    TBLPTRU = (uint8_t)(addr >> 16);
    TBLPTRH = (uint8_t)(addr >> 8);
    TBLPTRL = (uint8_t)addr;
    for (i = 0u; i < SECTOR_SIZE; i++) {
        asm("TBLRD*+");
        if (TABLAT != sector_buf[i]) return 3u;
    }
    return 0u;
}

static void jump_to_app(void)
{
    INTCON = 0;
    PIE3   = 0;
    RC1STA = 0;
    TX1STA = 0;
    T6CON  = 0;
    PIR4bits.TMR6IF = 0;
    /* 解锁 PPS，供应用按 RA7 选择 USB/J6 模式重新配置（规格书例 20-2） */
    PPSLOCK = 0x55u;
    PPSLOCK = 0xAAu;
    PPSLOCKbits.PPSLOCKED = 0;
    asm("CLRF BSR,0");
    asm("GOTO 0x0800");
}

static uint8_t sync_wait(void)
{
    uint16_t t0 = tick_256us;
    uint8_t  step = 0u, b;

    while ((uint16_t)(tick_256us - t0) < SYNC_TICKS) {
        tick_poll();
        if (PIR3bits.RC1IF) {
            if (RC1STAbits.OERR) {
                RC1STAbits.CREN = 0;
                RC1STAbits.CREN = 1;
            }
            b = RC1REG;
            if (b == sync_seq[step]) {
                if (++step == SYNC_LEN) return 1u;
            } else {
                step = (b == sync_seq[0]) ? 1u : 0u;
            }
        }
    }
    return 0u;
}

static uint8_t recv_byte(uint8_t *b)
{
    return uart_get(BYTE_TICKS, b);
}

void main(void)
{
    uint8_t  b, cmd, err;
    uint32_t addr;
    uint16_t len, crc, got, i;

    INTCON = 0;
    tick_init();
    uart_init();
    uart_puts("\r\naimika_bootloader v" BOOT_VERSION "\r\n");

    if (!sync_wait()) jump_to_app();

    uart_put(ACK);

    for (;;) {
        tick_poll();
        if (!recv_byte(&b) || b != STX) continue;

        crc = 0xFFFFu;
        if (!recv_byte(&cmd)) continue;
        crc = crc16_byte(crc, cmd);

        addr = 0ul;
        for (i = 0u; i < 4u; i++) {
            if (!recv_byte(&b)) break;
            addr = (addr << 8) | b;
            crc = crc16_byte(crc, b);
        }
        if (i != 4u) continue;

        len = 0u;
        for (i = 0u; i < 2u; i++) {
            if (!recv_byte(&b)) break;
            len = (uint16_t)((len << 8) | b);
            crc = crc16_byte(crc, b);
        }
        if (i != 2u) continue;

        if (cmd == CMD_PROG && addr >= APP_START && (addr & 0xFFu) == 0u
            && len == SECTOR_SIZE) {
            for (got = 0u; got < len; got++) {
                if (!recv_byte(&b)) break;
                sector_buf[got] = b;
                crc = crc16_byte(crc, b);
            }
        } else {
            got = 0u;
            for (i = 0u; i < len; i++) {
                if (!recv_byte(&b)) break;
                crc = crc16_byte(crc, b);
            }
            got = len;
        }
        if (got != len) continue;

        {   /* 校验 CRC16 高、低字节 */
            uint8_t hi, lo;
            if (!recv_byte(&hi) || !recv_byte(&lo)) continue;
            if (hi != (uint8_t)(crc >> 8) || lo != (uint8_t)crc) {
                uart_put(NAK);
                uart_put(0x01u);
                continue;
            }
        }

        if (cmd == CMD_PROG && addr >= RESERVED_FIRST && addr <= RESERVED_LAST
            && len == SECTOR_SIZE) {
            /* 保留区：不执行擦写，直接应答 ACK */
            uart_put(ACK);
        } else if (cmd == CMD_PROG && addr >= APP_START && (addr & 0xFFu) == 0u
            && len == SECTOR_SIZE) {
            err = nvm_program_sector(addr);
            NVMCON0bits.NVMEN = 0;
            if (err) {
                uart_put(NAK);
                uart_put(err);
            } else {
                uart_put(ACK);
            }
        } else if (cmd == CMD_READ && (addr & 0xFFu) == 0u && len == 0u) {
            uint16_t k;
            TBLPTRU = (uint8_t)(addr >> 16);
            TBLPTRH = (uint8_t)(addr >> 8);
            TBLPTRL = (uint8_t)addr;
            for (k = 0u; k < SECTOR_SIZE; k++) {
                asm("TBLRD*+");
                uart_put(TABLAT);
            }
        } else if (cmd == CMD_JUMP && len == 0u) {
            uint16_t guard = 20000u;
            uart_put(ACK);
            while (!TX1STAbits.TRMT && --guard) { }  /* 等 ACK 移位完成再关串口 */
            jump_to_app();
        } else {
            uart_put(NAK);
            uart_put(0x02u);
        }
    }
}
