/* ============================================================================
 * examples/hello_oled/main.c — 配合引导块的最小 OLED 示例（从 0x0800 起运行）
 *
 * 编译：在 bootloader 目录执行 ./build_app.sh examples/hello_oled
 *       （或 xc8-cc -mcpu=18F27Q10 -mdfp="<DFP>/xc8" -O0 -mcodeoffset=0x800 main.c -o hello_oled_app.hex）
 * 显示：SSD1309 128x64 OLED（I2C 地址 0x3C，SCL=RC3，SDA=RC4，复位=RC5）
 *       两行文字 + 底部反显标签显示启动模式：MODE BL（经引导块启动）/ MODE DIRECT（直接启动）
 * 串口：EUSART1 @ RB7(TX)/RB6(RX)，115200 8N1；收到字符 'R' 执行 RESET 回到引导块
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
#define OLED_ADDR  0x3Cu

/* 5x7 点阵字模：行优先，每字节低 5 位，bit4 为最左列 */
static const uint8_t font[][7] = {
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
    {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* D */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* - */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}  /* space */
};

static uint8_t fb[8][128];
static uint8_t boot_mode;   /* 1=经引导块启动，0=直接启动 */

static void uart_init(void)
{
    ANSELBbits.ANSELB7 = 0; TRISBbits.TRISB7 = 0; RB7PPS = 0x09;
    ANSELBbits.ANSELB6 = 0; TRISBbits.TRISB6 = 1; RX1PPS = 0x0E;
    SP1BRGH = 0;
    SP1BRGL = 138u;
    BAUD1CON = 0x08;
    TX1STA   = 0x24;
    RC1STA   = 0x90;
    PIR3bits.RC1IF = 0;
}

static void i2c_init(void)
{
    ANSELCbits.ANSELC3 = 0; LATC3 = 0; TRISC3 = 1;
    ANSELCbits.ANSELC4 = 0; LATC4 = 0; TRISC4 = 1;
    SSP2CON1bits.SSPEN = 0;
    RC3PPS     = 0x11;      /* RC3 <- SCL2 */
    RC4PPS     = 0x12;      /* RC4 <- SDA2 */
    SSP2CLKPPS = 0x13;      /* RC3 -> SCL2 */
    SSP2DATPPS = 0x14;      /* RC4 -> SDA2 */
    SSP2STAT   = 0x00;
    SSP2CON3   = 0x00;
    SSP2ADD    = 39u;       /* 64MHz/(4*40) = 400kHz */
    SSP2CON1   = 0x28;
    PIR3bits.SSP2IF = 0;
}

static uint8_t i2c_wait(uint16_t *guard)
{
    while (!PIR3bits.SSP2IF) {
        if (--(*guard) == 0u) return 0u;
    }
    PIR3bits.SSP2IF = 0;
    return 1u;
}

static uint8_t i2c_write(uint8_t addr7, const uint8_t *buf, uint8_t len)
{
    uint16_t guard = 20000u;
    uint8_t i;

    SSP2CON2bits.SEN = 1;
    if (!i2c_wait(&guard)) return 0u;
    SSP2BUF = (uint8_t)(addr7 << 1);
    if (!i2c_wait(&guard) || SSP2CON2bits.ACKSTAT) { SSP2CON2bits.PEN = 1; return 0u; }
    for (i = 0u; i < len; i++) {
        SSP2CON1bits.WCOL = 0;
        SSP2BUF = buf[i];
        if (!i2c_wait(&guard) || SSP2CON2bits.ACKSTAT) { SSP2CON2bits.PEN = 1; return 0u; }
    }
    SSP2CON2bits.PEN = 1;
    (void)i2c_wait(&guard);
    return 1u;
}

static void oled_cmd(uint8_t c)
{
    uint8_t b[2] = { 0x00u, c };
    (void)i2c_write(OLED_ADDR, b, 2u);
}

static void oled_page(uint8_t page, const uint8_t *data)
{
    uint8_t a[4] = { 0x00u, (uint8_t)(0xB0u | page), 0x00u, 0x10u };
    uint8_t line[129];
    uint8_t i;

    (void)i2c_write(OLED_ADDR, a, 4u);
    line[0] = 0x40u;
    for (i = 0u; i < 128u; i++) line[i + 1u] = data[i];
    (void)i2c_write(OLED_ADDR, line, 129u);
}

static void oled_init(void)
{
    static const uint8_t init_seq[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0x8D, 0x14, 0x20, 0x02, 0xA1, 0xC8, 0xDA, 0x12,
        0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, 0xA4, 0xA6
    };
    uint8_t i, p;

    ANSELCbits.ANSELC5 = 0;
    TRISC5 = 0;
    LATC5 = 1; __delay_ms(100);
    LATC5 = 0; __delay_ms(100);
    LATC5 = 1; __delay_ms(100);

    for (i = 0u; i < sizeof(init_seq); i++) oled_cmd(init_seq[i]);
    for (p = 0u; p < 8u; p++) oled_page(p, fb[p]);
    __delay_ms(100);
    oled_cmd(0xAF);
}

static uint8_t glyph_index(char c)
{
    if (c >= 'A' && c <= 'Z') {
        static const uint8_t map[] = {
            0,1,2,3,4,5, 99,6,7,99,8,9,10,99,11,12,99,13,14,15,99, 99,99,99,16,99
        };
        return map[c - 'A'];
    }
    if (c == '-') return 17u;
    return 18u;                 /* 空格及未定义字符 */
}

static void draw_text_at(uint8_t page, uint8_t x, const char *s, uint8_t yoff, uint8_t inverse)
{
    while (*s) {
        uint8_t gi = glyph_index(*s++);
        if (gi != 99u) {
            uint8_t row, col;
            for (row = 0u; row < 7u; row++) {
                uint8_t bits = font[gi][row];
                for (col = 0u; col < 5u; col++) {
                    if (bits & (1u << (4u - col))) {
                        if ((x + col) < 128u) {
                            uint8_t bit = (uint8_t)(1u << (row + yoff));
                            if (inverse) fb[page][x + col] &= (uint8_t)~bit;
                            else         fb[page][x + col] |= bit;
                        }
                    }
                }
            }
        }
        x = (uint8_t)(x + 6u);
    }
}

static void draw_text(uint8_t page, uint8_t x, const char *s)
{
    draw_text_at(page, x, s, 0u, 0u);
}

/* 底部反显标签：亮底暗字，水平居中，文字下移 1 行让顶部留 1px 亮边 */
static void draw_badge(uint8_t page, const char *s)
{
    const char *p = s;
    uint8_t len = 0u, tw, tx, bx, bw, i;

    while (*p++) len++;
    if (len == 0u) return;
    tw = (uint8_t)(len * 6u - 1u);
    tx = (uint8_t)((128u - tw) / 2u);
    bx = (uint8_t)(tx - 4u);
    bw = (uint8_t)(tw + 8u);
    for (i = 0u; i < bw; i++) {
        if ((bx + i) < 128u) fb[page][bx + i] = 0xFFu;
    }
    draw_text_at(page, tx, s, 1u, 1u);
}

/* 检测本次启动是否经过引导块：引导块 vectors.s 在 0x0008 写入 GOTO 0x0808
 * （字节 04 EF 04 F0），而 -mcodeoffset=0x800 编译的应用在 0x0000-0x07FF 为空白。
 * 4 字节比对整段写在汇编里——若让 C 代码读 TABLAT 与内联 TBLRD 混用，XC8 跟
 * 踪不到 asm 对 TABLAT 的副作用，会生成恒相等比较，结果总显示 MODE BL。
 *
 * 注意：本示例的常量表（字符串、字模、OLED 初始化序列）由 XC8 放进 0x1600 起
 * 的 smallconst，运行时访问只改写 TBLPTRL，TBLPTRH 沿用启动代码设好的基址。
 * 这里用表读检查引导块必须改 TBLPTR，返回前必须恢复，否则后面读到的全是
 * 0x00xx 段的引导块代码，会导致初始化序列和字模全错（表现为花屏/横条）。 */
static void detect_boot_mode(void)
{
    uint8_t gie = INTCONbits.GIE;
    uint8_t saved_u = TBLPTRU;
    uint8_t saved_h = TBLPTRH;
    uint8_t saved_l = TBLPTRL;

    INTCONbits.GIE = 0u;
    TBLPTRU = 0u;
    TBLPTRH = 0u;
    TBLPTRL = 0x08u;

    asm("MOVLB 0");
    asm("MOVLW 0x01");
    asm("MOVWF _boot_mode");
    asm("MOVLW 0x04");
    asm("TBLRD*+");
    asm("XORWF TABLAT,W");
    asm("BNZ ho_not_bl");
    asm("MOVLW 0xEF");
    asm("TBLRD*+");
    asm("XORWF TABLAT,W");
    asm("BNZ ho_not_bl");
    asm("MOVLW 0x04");
    asm("TBLRD*+");
    asm("XORWF TABLAT,W");
    asm("BNZ ho_not_bl");
    asm("MOVLW 0xF0");
    asm("TBLRD*+");
    asm("XORWF TABLAT,W");
    asm("BZ ho_done");
    asm("ho_not_bl:");
    asm("CLRF _boot_mode");
    asm("ho_done:");

    TBLPTRU = saved_u;
    TBLPTRH = saved_h;
    TBLPTRL = saved_l;

    INTCONbits.GIE = gie;
}

void main(void)
{
    uint8_t p;

    PPSLOCK = 0x55u; PPSLOCK = 0xAAu; PPSLOCKbits.PPSLOCKED = 0;
    INTCON = 0;
    for (p = 0u; p < 8u; p++) {
        uint8_t i;
        for (i = 0u; i < 128u; i++) fb[p][i] = 0u;
    }

    detect_boot_mode();

    uart_init();
    i2c_init();
    oled_init();

    for (p = 0u; p < 128u; p++) { fb[0][p] = 0xFFu; fb[7][p] = 0xFFu; }
    draw_text(2u, 13u, "AIMIKA BOOTLOADER");
    draw_text(4u, 19u, "TYPE-C FLASH OK");
    draw_badge(6u, boot_mode ? "MODE BL" : "MODE DIRECT");
    for (p = 0u; p < 8u; p++) oled_page(p, fb[p]);

    for (;;) {
        if (PIR3bits.RC1IF) {
            uint8_t b = RC1REG;
            if (b == 'R' || b == 'r') asm("RESET");
        }
    }
}
