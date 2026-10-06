/*
 * esc_image_profile.h —— 固件镜像 profile 选择器（阶段 1 最小集）
 *
 * 阶段 1 固定为 production（无控制台、无主动遥测、无电机测试、无阶段信标）。
 * Task 6 把本文件扩成完整的 profile 表，并让 tools/build-profile.sh 与
 * tools/verify-image-profile.py 消费同一份定义。
 *
 * ⚠ 不要用 C251 命令行 -D 切换 profile：本工程实测 C251 命令行不接受 -D 宏。
 */
#ifndef INC_ESC_IMAGE_PROFILE_H_
#define INC_ESC_IMAGE_PROFILE_H_

#define ESC_IMAGE_PROFILE_PRODUCTION  0
#define ESC_IMAGE_PROFILE_SERVICE     1

#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION

/* 派生开关：阶段 1 一律关闭，Task 6 按 profile 展开 */
#ifndef ESC_DEBUG_UART_ENABLE
#define ESC_DEBUG_UART_ENABLE  0
#endif
#ifndef ESC_BRINGUP_LED
#define ESC_BRINGUP_LED       0
#endif
#ifndef ESC_MOTOR_TEST_ENABLE
#define ESC_MOTOR_TEST_ENABLE 0
#endif

#endif /* INC_ESC_IMAGE_PROFILE_H_ */
