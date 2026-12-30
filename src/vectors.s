; 中断向量重定向：CN2710 无 IVT，硬件向量固定在 0x0008 / 0x0018。
; 应用经 -mcodeoffset=0x800 编译，其中断入口在 0x0808 / 0x0818。
; XC8 汇编 ORG 以指令字为单位（delta=2）：ORG 0x0004 → 字节地址 0x0008，
; ORG 0x000C → 字节地址 0x0018；GOTO 的操作数为字节地址。
    PSECT boot_vectors,class=CODE,abs,ovrld,delta=2
    ORG 0x0004
    GOTO 0x0808
    ORG 0x000C
    GOTO 0x0818
