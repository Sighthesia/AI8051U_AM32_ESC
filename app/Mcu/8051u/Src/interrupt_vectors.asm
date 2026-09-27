            CSEG    AT 121BH
            LJMP    10FBH

/*
 * 扩展中断向量跳板
 *
 * 背景：AI8051U 的中断向量表位于 INTVECTOR 基址 + 8n + 3。工程在
 *       app/AM32_AI8051U.uvproj 里设了 INTVECTOR(0x1000)，所以
 *       vector n 的 LJMP 被 C251 放在 0x1000 + 8n + 3。
 *       （参考工程 docs/ref/Icey7122_AM32_AI8051U/AM32_AI8051U_2.18
 *        用的是同一个 INTVECTOR(0x1000)，且 Timer0/UART1/Timer4 等
 *        向量 0~31 都能正常工作，可以反证这个基址是对的。）
 *
 * 问题：C251 只接受 `interrupt 0 ... 31` 语法。编号 >= 32 的扩展向量
 *       （如 P4INT_VECTOR = 41）会报
 *           error C168: interrupt: value not in range 0 ... 31
 *       于是扩展向量只能「先挂到一个 <=31 的合法向量上，再用汇编跳板
 *       把硬件向量指过去」。
 *
 * 为什么要跳转板：硬件从 0x1000+8n+3 取指，而 C251 只会把 <=31 的
 *       中断生成到 0x1000 以上。扩展向量的那个地址我们写不出来，
 *       只能手写一条 LJMP。
 *
 * ⚠ 跳板里的目标地址是硬编码的，与 INTVECTOR 基址和向量占用情况强相关。
 *   改动 <IncludePath> 之外的 C251 选项、增删中断向量、或改 INTVECTOR
 *   之后，必须重新核对 app/Listings/AM32_AI8051U.map 里的实际地址，
 *   同步更新本文件。核对方法：grep '?PR?IV?' app/Listings/*.map
 */

; ---- P4 端口中断（过零检测）--------------------------------------------
; hardware vector 41 -> 0x1000 + 8*41 + 3 = 0x114B
; ISR 实体挂在 USER_VECTOR(13) -> 0x1000 + 8*13 + 3 = 0x106B
; 见 app/Mcu/8051u/Inc/stc8051u_it.h 的 CMP_IRQHandler
            CSEG    AT 114BH
            LJMP    106BH

; ---- Timer11（转速调试台采样）------------------------------------------
; hardware vector 31 -> 0x1000 + 8*31 + 3 = 0x10FB
; 注意：0x121 这条跳板是沿用下来的，实测有效；vendor 头文件把
;       TMR11_VECTOR 标为 67 / 0x021B，与 0x121 不一致，尚未查证。
;       ESC_DEBUG_CONSOLE 默认关闭，该跳板当前不参与运行。
            CSEG    AT 121BH
            LJMP    10FBH

            END
