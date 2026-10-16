/* Compile-time image profiles. Select profiles only through build-profile.sh. */
#ifndef INC_ESC_IMAGE_PROFILE_H_
#define INC_ESC_IMAGE_PROFILE_H_

#define ESC_IMAGE_PROFILE_PRODUCTION   0
#define ESC_IMAGE_PROFILE_SERVICE      1
#define ESC_IMAGE_PROFILE_BENCH        2
#define ESC_IMAGE_PROFILE_FULL_BRINGUP 3
#define ESC_IMAGE_PROFILE_P17_BRINGUP  4
#define ESC_IMAGE_PROFILE_POWER_BRINGUP 5

/* The checked-in selector must remain production. */
#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION

/* Production contains only the standalone AM32 motor engine. */
#if ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_PRODUCTION
#define ESC_MINIMAL_ENGINE             1  /* open-loop -> BEMF -> 30-degree engine */
#define ESC_DEBUG_UART_ENABLE          0
#define ESC_RUNTIME_CONFIG_ENABLE      0
#define ESC_MOTOR_TEST_ENABLE          0
#define ESC_BRINGUP_LED                0
#define ESC_RESET_DIAG_ENABLE          0
#define ESC_BOOT_TRACE                 0
#define ESC_SERIAL_TELEMETRY_ENABLE    0
#define ESC_POWER_STAGE_ENABLE         0
#define ESC_IMAGE_ISOLATED_UART_LOOP   0
#define ESC_UART_BRINGUP               0
#define ESC_UART_BRINGUP_P1            0
#define ESC_UART_RAW_RX_ACK             0
#define ESC_UART_RX_PROBE               0
#define ESC_UART_SOFT_TEST              0
#define ESC_ISR_TIMING_PROBE            0
#define ESC_P17_BRINGUP                 0
#define ESC_POWER_BRINGUP_ENABLE        0
#define ESC_WATCHDOG_ENABLE             0

/* Service adds addressed UART replies and removes motor-control load so the
 * console can be tested independently of the 20kHz control path. */
#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_SERVICE
#define ESC_MINIMAL_ENGINE             0
#define ESC_DEBUG_UART_ENABLE          1
#define ESC_RUNTIME_CONFIG_ENABLE      0
#define ESC_MOTOR_TEST_ENABLE          0
#define ESC_BRINGUP_LED                0
#define ESC_RESET_DIAG_ENABLE          0
#define ESC_BOOT_TRACE                 0
#define ESC_SERIAL_TELEMETRY_ENABLE    0
#define ESC_POWER_STAGE_ENABLE         0
#define ESC_IMAGE_ISOLATED_UART_LOOP   0
#define ESC_UART_BRINGUP               0
#define ESC_UART_BRINGUP_P1            0
#define ESC_UART_RAW_RX_ACK             0
#define ESC_UART_RX_PROBE               0
#define ESC_UART_SOFT_TEST              0
#define ESC_ISR_TIMING_PROBE            0
#define ESC_P17_BRINGUP                 0
#define ESC_POWER_BRINGUP_ENABLE        0

/* Bench label is reserved; unsupported write/test paths stay absent. */
#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_BENCH
#define ESC_MINIMAL_ENGINE             0
#define ESC_DEBUG_UART_ENABLE          1
#define ESC_RUNTIME_CONFIG_ENABLE      0
#define ESC_MOTOR_TEST_ENABLE          0
#define ESC_BRINGUP_LED                0
#define ESC_RESET_DIAG_ENABLE          0
#define ESC_BOOT_TRACE                 0
#define ESC_SERIAL_TELEMETRY_ENABLE    0
#define ESC_POWER_STAGE_ENABLE         0
#define ESC_IMAGE_ISOLATED_UART_LOOP   0
#define ESC_UART_BRINGUP               0
#define ESC_UART_BRINGUP_P1            0
#define ESC_UART_RAW_RX_ACK             0
#define ESC_UART_RX_PROBE               0
#define ESC_UART_SOFT_TEST              0
#define ESC_ISR_TIMING_PROBE            0
#define ESC_P17_BRINGUP                 0
#define ESC_POWER_BRINGUP_ENABLE        0

/* Console-only bring-up; no GPIO beacon or UART pin remap is implied. */
#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_FULL_BRINGUP
#define ESC_MINIMAL_ENGINE             0
#define ESC_DEBUG_UART_ENABLE          1
#define ESC_RUNTIME_CONFIG_ENABLE      0
#define ESC_MOTOR_TEST_ENABLE          0
#define ESC_BRINGUP_LED                0
#define ESC_RESET_DIAG_ENABLE          0
#define ESC_BOOT_TRACE                 0
#define ESC_SERIAL_TELEMETRY_ENABLE    0
#define ESC_POWER_STAGE_ENABLE         0
#define ESC_IMAGE_ISOLATED_UART_LOOP   0
#define ESC_UART_BRINGUP               0
#define ESC_UART_BRINGUP_P1            0
#define ESC_UART_RAW_RX_ACK             0
#define ESC_UART_RX_PROBE               0
#define ESC_UART_SOFT_TEST              0
#define ESC_ISR_TIMING_PROBE            0
#define ESC_P17_BRINGUP                 0
#define ESC_POWER_BRINGUP_ENABLE        0

/* Isolated P1.7/UART1 diagnostic; this image cannot run the ESC. */
#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_P17_BRINGUP
#define ESC_MINIMAL_ENGINE             0
#define ESC_DEBUG_UART_ENABLE           0
#define ESC_RUNTIME_CONFIG_ENABLE       0
#define ESC_MOTOR_TEST_ENABLE          0
#define ESC_BRINGUP_LED                0
#define ESC_RESET_DIAG_ENABLE          0
#define ESC_BOOT_TRACE                 0
#define ESC_SERIAL_TELEMETRY_ENABLE   0
#define ESC_POWER_STAGE_ENABLE        0
#define ESC_IMAGE_ISOLATED_UART_LOOP  0
#define ESC_UART_BRINGUP              0
#define ESC_UART_BRINGUP_P1           0
#define ESC_UART_RAW_RX_ACK           0
#define ESC_UART_RX_PROBE             0
#define ESC_UART_SOFT_TEST            0
#define ESC_ISR_TIMING_PROBE          0
#define ESC_P17_BRINGUP               1
#define ESC_POWER_BRINGUP_ENABLE      0

/* Temporary hardware power-stage bring-up. UART-only command loop remains
 * active, while PWMA/CMP are available for explicitly addressed tests. */
#elif ESC_IMAGE_PROFILE == ESC_IMAGE_PROFILE_POWER_BRINGUP
#define ESC_MINIMAL_ENGINE              0
#define ESC_DEBUG_UART_ENABLE           1
#define ESC_RUNTIME_CONFIG_ENABLE       0
#define ESC_MOTOR_TEST_ENABLE           0
#define ESC_BRINGUP_LED                 0
#define ESC_RESET_DIAG_ENABLE           0
#define ESC_BOOT_TRACE                  0
#define ESC_SERIAL_TELEMETRY_ENABLE    0
#define ESC_POWER_STAGE_ENABLE         0
#define ESC_IMAGE_ISOLATED_UART_LOOP   0
#define ESC_UART_BRINGUP               0
#define ESC_UART_BRINGUP_P1            0
#define ESC_UART_RAW_RX_ACK            0
#define ESC_UART_RX_PROBE              0
#define ESC_UART_SOFT_TEST             0
#define ESC_ISR_TIMING_PROBE           0
#define ESC_P17_BRINGUP                0
#define ESC_POWER_BRINGUP_ENABLE       1

#else
#error "Unknown ESC_IMAGE_PROFILE"
#endif

#if ESC_POWER_STAGE_ENABLE
#error "No image profile may enable the power stage automatically"
#endif

#if ESC_DEBUG_UART_ENABLE && ESC_IMAGE_ISOLATED_UART_LOOP
#error "The addressed console cannot share UART1 with an isolated UART image"
#endif

#if ESC_RUNTIME_CONFIG_ENABLE || ESC_MOTOR_TEST_ENABLE || \
    ESC_SERIAL_TELEMETRY_ENABLE || ESC_BRINGUP_LED || \
    ESC_RESET_DIAG_ENABLE || ESC_BOOT_TRACE
#error "Diagnostic write, telemetry, and bring-up paths are not implemented in this port"
#endif

#if ESC_P17_BRINGUP && (ESC_DEBUG_UART_ENABLE || ESC_RUNTIME_CONFIG_ENABLE || \
    ESC_MOTOR_TEST_ENABLE || ESC_SERIAL_TELEMETRY_ENABLE || \
    ESC_POWER_STAGE_ENABLE || ESC_IMAGE_ISOLATED_UART_LOOP || \
    ESC_UART_BRINGUP || ESC_UART_BRINGUP_P1 || ESC_UART_RAW_RX_ACK || \
    ESC_UART_RX_PROBE || ESC_UART_SOFT_TEST || ESC_ISR_TIMING_PROBE)
#error "P17 bring-up must remain an isolated, power-stage-off image"
#endif

#if ESC_POWER_BRINGUP_ENABLE && (!ESC_DEBUG_UART_ENABLE || ESC_POWER_STAGE_ENABLE || \
    ESC_P17_BRINGUP)
#error "Power bring-up requires UART debug, power stage default off, and no P17 loop"
#endif

#endif /* INC_ESC_IMAGE_PROFILE_H_ */
