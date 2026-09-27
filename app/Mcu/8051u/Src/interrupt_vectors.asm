/*
 * 扩展中断向量跳板
 *
 * 背景：AI8051U 的硬件中断向量表位于【程序基址 + 8n + 3】。这一点由
 *       厂商头文件 stc8051u_32bit.h 的标注反证：
 *           #define INT0_VECTOR      0   //0003H
 *           #define TMR0_VECTOR      1   //000BH
 *           #define UART1_VECTOR     4   //0023H
 *           #define DMA_ADC_VECTOR  48   //0183H
 *       每个标注都等于 8n+3，即基址是程序起点，没有额外偏移。
 *
 *       C251 用 INTVECTOR(n) 告诉编译器「向量表放在哪」。本工程现在设
 *       INTVECTOR(0x0000)，与上面的硬件公式一致。
 *
 *       ⚠ 之前这里设的是 INTVECTOR(0x1000)。那个值只在【有 bootloader】
 *       时成立：bootloader 占 0x0000-0x0FFF 并在跳转前把向量基址改到
 *       +0x1000。弃用 bootloader、STC-ISP 直烧之后没有任何代码再改基址，
 *       向量会整体偏 0x1000，所有中断都跳进代码区。
 *
 * 问题：C251 只接受 `interrupt 0 ... 31` 语法。编号 >= 32 的扩展向量
 *       （如 P4INT_VECTOR = 41）会报
 *           error C168: interrupt: value not in range 0 ... 31
 *       于是扩展向量只能「先挂到一个 <=31 的合法向量上，再用汇编跳板
 *       把硬件向量指过去」。
 *
 * 为什么要跳转板：C251 只为 <=31 的中断生成 0x0000+8n+3 处的 LJMP。
 *       扩展向量的那个地址我们写不出来，只能手写一条 LJMP。
 *
 * ⚠ 跳板里的目标地址是硬编码的，与 INTVECTOR 基址和向量占用情况强相关。
 *   改动 <IncludePath> 之外的 C251 选项、增删中断向量、或改 INTVECTOR
 *   之后，必须重新核对 app/Listings/AM32_AI8051U.map 里的实际地址，
 *   同步更新本文件。核对方法：grep '?PR?IV?' app/Listings/*.map
 *
 *   顺带解掉一个长期悬案：旧注释记录「vendor 头把 TMR11_VECTOR 标为
 *   67 / 0x021B，与 0x121 不一致，尚未查证」。在 INTVECTOR(0x1000) 下
 *   两者确实对不上（0x1000+0x21B = 0x121B）；在 INTVECTOR(0x0000) 下
 *   8*67+3 = 0x021B，完全一致 —— 这也是基址应为 +0 的旁证。
 */

; ---- P4 端口中断（过零检测）--------------------------------------------
; hardware vector 41 -> 0x0000 + 8*41 + 3 = 0x014B
; ISR 实体挂在 USER_VECTOR(13) -> 0x0000 + 8*13 + 3 = 0x006B
; 见 app/Mcu/8051u/Inc/stc8051u_it.h 的 CMP_IRQHandler
            CSEG    AT 014BH
            LJMP    006BH

; ---- Timer11（转速调试台采样）------------------------------------------
; hardware vector 67 -> 0x0000 + 8*67 + 3 = 0x021B
; 注意：TMR11_VECTOR 在厂商头里标为 67，不是 stc8051u_it.c 里挂的 31。
;       31 是 C251 允许的合法编号，67 是硬件真实编号，跳板把后者指向前者。
;       ESC_DEBUG_CONSOLE 默认关闭，该跳板当前不参与运行。
            CSEG    AT 021BH
            LJMP    00FBH

            END
