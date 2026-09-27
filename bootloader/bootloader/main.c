/*
  bootloader for AM32 ESC firmware — AI8051U (STC8051U-32Bit Series)

  上游蓝本：docs/ref/AM32-bootloader/bootloader/main.c @ BOOTLOADER_VERSION 19
  C251 骨架：docs/ref/Icey7122_AM32_AI8051U/AM32_Bootloader_AI8051U/bootloader/main.c

  based on https://github.com/AlkaMotors/AT32F421_AM32_Bootloader

  与上游的差异（全部为平台适配，不改协议）：
   - 通信脚 P1.6 单线收发切换，19200 8N1
   - 64KB flash：EEPROM_START_ADD = 0xFF0000 + 0xF800
   - 刷写期间强制栅极驱动关断（见 bl_board_init）
   - C90 语法：VLA 换成定长缓冲、循环变量提到块首、结构体初始化不用指定初始化器
*/
#include "main.h"
#include <string.h>

#include "version.h"
#include "nstdbool.h"
#include "eeprom.h"

//#define USE_ADC_INPUT      // will go right to application and ignore eeprom
//#define UPDATE_EEPROM_ENABLE
//#define BOOTLOADER_TEST_CLOCK
//#define BOOTLOADER_TEST_STRING
//#define DISABLE_JUMP
//#define SERIAL_STATS

/*
  enable checking for software reset for jump.
  generally on a software reset we do want to stay in the bootloader
  if the signal pin is floating, but disabling this can be useful for
  CAN testing
*/
#define CHECK_SOFTWARE_RESET 1

/*
  enable checking for eeprom configured before jump
  disabling this can be useful for CAN development
*/
#define CHECK_EEPROM_BEFORE_JUMP 1

/*
  should we update the bootloader version in eeprom?
 */
#define UPDATE_EEPROM_ENABLE 1

#ifndef MCU_FLASH_START
#define MCU_FLASH_START 0xFF0000
#endif

#ifndef FIRMWARE_RELATIVE_START
#define FIRMWARE_RELATIVE_START 0x1000
#endif

#ifndef EEPROM_MAX_SIZE
#define EEPROM_MAX_SIZE 1024	// must be multiple of 256
#endif

/*
  Bootloader 通信脚：单线收发，用 P3.0（网表 RXD_1 / U1.6，排针 U4.3）。

  为什么不用 P1.6：
    网表上 CTRL_RX（CN3.2）是两路共享的总线，经 R1、R3 分别到
    U1.3(P1.6) 和 U5.3(P1.6)。而 AM32 的 4-way bootloader 协议
    没有节点寻址，从 CN3 发一条刷写命令，两颗 MCU 的 bootloader
    都会应答、RX 上两路数据叠加 —— 刷固机必然碰撞，一次只能接一路。

    改到 P3.0 后，每颗 MCU 有自己的 ISP 排针（U4→U1、U8→U5），
    刷写路径完全不碰共享总线。

  为什么可行：
    Bootloader 跑在固件之前，此时 UART1 还在复位默认的 P3.0/P3.1
    （固件的重映射 P_SW1 |= 0x80 要到 UART1_Init() 才生效），
    而 bootloader 从不初始化 UART1，所以这个脚完全空闲可拿来做位翻。
    跳过固件后 P3.0 也不再被占用。

  代价：Esc Configurator 刷固件时要选 U4/U8 对应的那个 COM 口，
        而不是 CN3。

  pin_code 会写进 devinfo（0x30 = P3.0）。固件的 checkDeviceInfo()
  只读 flash size code，不校验 pin code，所以两边不必强制一致；
  但刷完固件后建议用同一份 bootloader，避免 Configurator 显示的
  pin code 与实际接线不符。
 */
#define USE_P30

#ifdef USE_P30
#define input_pin			P30
#define input_port			P3
#define mode_set_pin		GPIO_ModePin_0
#define PIN_NUMBER			0
#define PORT_LETTER			3

#elif defined(USE_P16)
/* 旧方案：共享总线上的 P1.6。刷固机会碰撞，仅供单台调试使用。 */
#define input_pin			P16
#define input_port			P1
#define mode_set_pin		GPIO_ModePin_6
#define PIN_NUMBER			6
#define PORT_LETTER			1

#else
#error "Bootloader comms pin not defined"
#endif

static uint16_t invalid_command;

#include "blutil.h"

#ifndef BOARD_FLASH_SIZE
#error "must define BOARD_FLASH_SIZE"
#endif

#define PIN_CODE (PORT_LETTER << 4 | PIN_NUMBER)

/*
  固件名存放位置：非 CAN 固件直接放在 eeprom 区之前。
  （定义在 devinfo 之前，devinfo 的 filename_start 要用它）
 */
#define FILE_NAME_ADD		(EEPROM_START_ADD - 32)

/*
  currently only support 32, 64 or 128 k flash
 */
#if BOARD_FLASH_SIZE == 32
#define EEPROM_START_ADD (uint32_t)(MCU_FLASH_START + 0x7c00)
#define FLASH_SIZE_CODE 0x1f
#define ADDRESS_SHIFT 0

#elif BOARD_FLASH_SIZE == 64
#define EEPROM_START_ADD (uint32_t)(MCU_FLASH_START + 0xf800)
#define FLASH_SIZE_CODE 0x35
#define ADDRESS_SHIFT 0

#elif BOARD_FLASH_SIZE == 128
#define EEPROM_START_ADD (uint32_t)(MCU_FLASH_START + 0x1f800)
#define FLASH_SIZE_CODE 0x2B
#define ADDRESS_SHIFT 2	// addresses from the bl client are shifted 2 bits before being used
#else
#error "unsupported BOARD_FLASH_SIZE"
#endif

/*
  a bootloader protocol version, sent as byte 8 in the deviceInfo
  this should change when the configurator applications need to know
  about a changed feature set in the bootloader

  v2: magic flash addresses (ADDRESS_MAGIC_EEPROM, ADDRESS_MAGIC_FILE_NAME) supported
  v3: supports ADDRESS_MAGIC_DEVINFO
 */
#define BOOTLOADER_PROTOCOL_VERSION 3

/*
  the devinfo structure tells the configuration client our pin code,
  flash size and device type. It can also be used by the main firmware
  to confirm we have the right eeprom address and pin code. We have 2
  32bit magic values so the main firmware can confirm the bootloader
  supports this feature
 */
#define DEVINFO_MAGIC1 0x5925e3da
#define DEVINFO_MAGIC2 0x4eb863d9

/*
  devinfo 页布局 —— 必须与上游 ARM/GCC 的 `__attribute__((packed))` 逐字节等价：
    0   magic1            (4)  小端
    4   magic2            (4)  小端
    8   deviceInfo[9]     '4','7','1', pin code, flash size code, 0x06, 0x06,
                           protocol version, 0x30
    17  length
    18  address_shift
    19  firmware_start    (2)  小端 ← 注意是奇地址！
    21  filename_start    (2)  小端
    23  eeprom_start      (2)  小端
    25  tune_start        (2)  小端
  合计 27 字节。

  为什么用 uint8_t 数组手写字节、而不是结构体：
   1) packed 布局里 firmware_start 等落在奇地址（19/21/23/25）。C251 的结构体
      成员按自然对齐，会自动补位到偶地址，于是即使加显式 pad 也只会得到
      28 字节 + 偶地址 —— 与上游不等价，v3 客户端按小端解析会全部读错。
   2) C251 是 MSB-first 存放多字节量，而客户端是按 ARM 的小端 blob 解析的。
      直接把字节显式写成小端，才能让这块 flash 的内容与上游 bootloader
      产出的完全一致。

  代价：固件侧 app/Src/main.c 的 checkDeviceInfo() 用 C251 编译器读这四个
  magic，会因字节序不符而提前 return。已让固件侧同时接受两种字节序。
*/
#define DEVINFO_LENGTH 27
#define DEVINFO_ADDRESS (MCU_FLASH_START + FIRMWARE_RELATIVE_START - 32)
#define DEVINFO_DEVICEINFO_OFFSET 8
#define DEVINFO_DEVICEINFO_LENGTH 9

/* 展开成小端字节序列 */
#define LE8(v)		((uint8_t)((v) & 0xFF))
#define LE16(v)		LE8((v)), LE8(((v) >> 8) & 0xFF)
#define LE32(v)		LE16((v) & 0xFFFF), LE16(((v) >> 16) & 0xFFFF)

static const uint8_t devinfo[DEVINFO_LENGTH] _at_ (DEVINFO_ADDRESS) = {
	LE32(DEVINFO_MAGIC1),											/* magic1 */
	LE32(DEVINFO_MAGIC2),											/* magic2 */
	'4', '7', '1', PIN_CODE, FLASH_SIZE_CODE, 0x06, 0x06,
	BOOTLOADER_PROTOCOL_VERSION, 0x30,								/* deviceInfo[9] */
	DEVINFO_LENGTH,													/* length */
	ADDRESS_SHIFT,													/* address_shift */
	LE16((uint32_t)(FIRMWARE_RELATIVE_START >> ADDRESS_SHIFT)),	/* firmware_start */
	LE16((uint32_t)(FILE_NAME_ADD >> ADDRESS_SHIFT)),				/* filename_start */
	LE16((uint32_t)(EEPROM_START_ADD >> ADDRESS_SHIFT)),			/* eeprom_start */
	LE16((uint32_t)((EEPROM_START_ADD + 48U) >> ADDRESS_SHIFT))	/* tune_start */
};

typedef void (*pFunction)(void);

#define APPLICATION_ADDRESS		(uint32_t)(MCU_FLASH_START + FIRMWARE_RELATIVE_START)

/* magic address for EEPROM region */
#define ADDRESS_MAGIC_EEPROM		0x20
/* magic address for FILE_NAME */
#define ADDRESS_MAGIC_FILE_NAME		0x21
/* magic address for continue transfer from last read */
#define ADDRESS_MAGIC_CONTINUE		0x22
/* magic address that maps to the devinfo structure in flash */
#define ADDRESS_MAGIC_DEVINFO		0x23

#define CMD_RUN					0x00
#define CMD_PROG_FLASH			0x01
#define CMD_ERASE_FLASH			0x02
#define CMD_READ_FLASH_SIL		0x03
#define CMD_VERIFY_FLASH			0x03
#define CMD_VERIFY_FLASH_ARM		0x04
#define CMD_READ_EEPROM			0x04
#define CMD_PROG_EEPROM			0x05
#define CMD_READ_SRAM			0x06
#define CMD_READ_FLASH_ATM		0x07
#define CMD_KEEP_ALIVE			0xFD
#define CMD_SET_ADDRESS			0xFF
#define CMD_SET_BUFFER			0xFE

static char receiveByte;
static bool messagereceived;
static int cmd;
static int received;
static bool initialized;

/*
  mark that a validated 4-way command was just handled.
  本目标不带 DroneCAN，这里只保留钩子以便与上游行为对齐（不改变协议）。
 */
static void mark_serial_active(void)
{
}

static uint8_t xdata rxBuffer[258];
static uint8_t xdata payLoadBuffer[256];
static uint8_t rxbyte;
static uint32_t address;
static uint32_t continue_address;

static uint16_t len;
static uint16_t payload_buffer_size;
static char incoming_payload_no_command;

static void sendString(uint8_t dat[], int length);
static void receiveBuffer(void);
static void serialwriteChar(uint8_t dat);
static void serialwriteOneChar(uint8_t dat);

#define BAUDRATE		19200
#define BITTIME		52	// 1000000/BAUDRATE
#define HALFBITTIME	26	// 500000/BAUDRATE

/* 用于字节级计时 */
static uint16_t us_start;

static void bl_timer_reset(void)
{
	us_start = bl_timer_us();
}

static uint16_t bl_timer_elapsed(void)
{
	return (uint16_t)(bl_timer_us() - us_start);
}

static void delayMicroseconds(uint16_t micros)
{
	bl_timer_reset();
	while (bl_timer_elapsed() < micros) {
	}
}

/*
  跳转到应用固件前的合法性检查
 */
static void jump(void)
{
#ifndef DISABLE_JUMP
	uint8_t value;
	const uint8_t *app;

#if CHECK_EEPROM_BEFORE_JUMP
	value = *(unsigned char far *)EEPROM_START_ADD;
	if (value != 0x01) {
		/* eeprom 首字节没被写过，说明配置工具还没下发过参数，不跳转 */
		invalid_command = 0;
		return;
	}
#endif
#ifndef DISABLE_APP_HEADER_CHECKS
	/*
	  C251 应用的第一条指令是 LJMP：opcode 0x02。

	  注意：固件工程（app/AM32_AI8051U.uvproj）的 IROM 从 0xFF0000 起，
	  把 0xFF0003-0xFF1003 设为 RESERVED MEMORY，启动 LJMP 链在 0xFF0000、
	  正文从 0xFF1004 起。也就是说固件镜像本身是按 0xFF0000 链接的，
	  必须由刷写流程（见 README「刷写流程」第 4 步）把 hex 首条记录地址
	  从 0000 改成 1000 之后，才会落到 FIRMWARE_RELATIVE_START 上。
	  若漏掉这一步，这里读到的是擦除态 0xFF，jump() 会拒绝跳转 ——
	  这是有意的「失败要响」而不是「静默跑飞」。

	  只校验 opcode，不反推 LJMP 的跳转目标：C251 的 LJMP 操作数是
	  16 位段内地址，在 >64KB 的 flash 映射（0xFF0000 起）下语义与
	  8051 原生的 16 位 CODE 空间并不等价，推错一次就直接挡住启动。
	 */
	app = (const unsigned char far *)(MCU_FLASH_START + FIRMWARE_RELATIVE_START);
	if (app[0] != 0x02) {
		invalid_command = 0;
		return;
	}
#endif
	bl_led_off();
	bl_prepare_for_jump();
	jump_to_application();
#endif
}

/*
  16 bit CRC
 */
uint16_t crc16(const uint8_t *pBuff, uint16_t length)
{
	uint16_t ret = 0;
	uint16_t i;
	uint8_t j;
	uint8_t xb;

	for (i = 0; i < length; i++) {
		xb = pBuff[i];
		for (j = 0; j < 8; j++) {
			if (((xb & 0x01) ^ (ret & 0x0001)) != 0) {
				ret >>= 1;
				ret ^= 0xA001;
			} else {
				ret >>= 1;
			}
			xb = (uint8_t)(xb >> 1);
		}
	}
	return ret;
}

static bool checkCrc(uint8_t *pBuff, uint16_t length)
{
	uint16_t crcin = (uint16_t)((uint16_t)pBuff[length] | ((uint16_t)pBuff[length + 1] << 8));
	uint16_t crc2 = crc16(pBuff, length);

	return (crcin == crc2) ? true : false;
}

static void setReceive(void)
{
	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IPU);
	received = 0;
}

static void setTransmit(void)
{
	/* 先置高再切输出，保证空闲态是高电平 */
	gpio_set(input_port, input_pin);
	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_Out_PP);

	/*
	  让发送方有时间切到接收。
	  只在 deviceInfo 已经发过之后才延时，避免影响 iNAV 首次握手。
	*/
	if (initialized) {
		delayMicroseconds(BITTIME);
	}
}

static void serialwriteOneChar(uint8_t c)
{
	setTransmit();
	serialwriteChar(c);
	setReceive();
}

static void send_ACK(void)
{
	serialwriteOneChar(0x30);	/* good ack! */
	invalid_command = 0;
	mark_serial_active();
}

static void send_BAD_ACK(void)
{
	serialwriteOneChar(0xC1);	/* bad command message. */
	invalid_command++;
}

static void send_BAD_CRC_ACK(void)
{
	serialwriteOneChar(0xC2);	/* bad crc. */
	invalid_command++;
}

static void sendDeviceInfo(void)
{
	/* 只发 9 字节 deviceInfo 签名，magic 与后面的字段留给 magic 0x23 按需读取 */
	sendString((uint8_t *)&devinfo[DEVINFO_DEVICEINFO_OFFSET], DEVINFO_DEVICEINFO_LENGTH);
	initialized = true;
	mark_serial_active();
}

static bool checkAddressWritable(uint32_t addr)
{
	return (addr >= APPLICATION_ADDRESS) ? true : false;
}

static void decodeInput(void)
{
	uint16_t i;

	if (incoming_payload_no_command) {
		len = payload_buffer_size;

		if (checkCrc(rxBuffer, len)) {
			memset(payLoadBuffer, 0, sizeof(payLoadBuffer));
			for (i = 0; i < len; i++) {
				payLoadBuffer[i] = rxBuffer[i];
			}
			send_ACK();
			incoming_payload_no_command = 0;
			return;
		} else {
			send_BAD_CRC_ACK();
			return;
		}
	}

	cmd = rxBuffer[0];

	if (rxBuffer[16] == 0x7d) {
		if (rxBuffer[8] == 13 && rxBuffer[9] == 66) {
			sendDeviceInfo();
			rxBuffer[20] = 0;
		}
		return;
	}

	if (rxBuffer[20] == 0x7d) {
		if (rxBuffer[12] == 13 && rxBuffer[13] == 66) {
			sendDeviceInfo();
			rxBuffer[20] = 0;
			return;
		}
	}
	if (rxBuffer[40] == 0x7d) {
		if (rxBuffer[32] == 13 && rxBuffer[33] == 66) {
			sendDeviceInfo();
			rxBuffer[20] = 0;
			return;
		}
	}

	if (cmd == CMD_RUN) {
		/* starts the main app */
		if ((rxBuffer[1] == 0) && (rxBuffer[2] == 0) && (rxBuffer[3] == 0)) {
			invalid_command = 101;
		}
	}

	if (cmd == CMD_PROG_FLASH) {
		len = 2;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}
		if (!checkAddressWritable(address)) {
			send_BAD_ACK();
			return;
		}

		if (address == EEPROM_START_ADD && payload_buffer_size > 2) {
			/*
			  写 eeprom 区时把缓冲区里的 bootloader 版本号替换成正确的值，
			  这样 update_EEPROM() 往往就不需要再擦写一次 flash
			*/
			payLoadBuffer[2] = BOOTLOADER_VERSION;
		}

		if (!save_flash_nolib(payLoadBuffer, payload_buffer_size, address)) {
			send_BAD_ACK();
		} else {
			send_ACK();
		}
		return;
	}

	if (cmd == CMD_SET_ADDRESS) {
		/* 输入格式：CMD, 00 , addr high, addr low, crclb , crchb */
		len = 4;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}

		invalid_command = 0;

		address = (uint32_t)((uint32_t)rxBuffer[2] << 8 | rxBuffer[3]);

		/* 特殊 magic 地址 */
		if (address == ADDRESS_MAGIC_EEPROM) {
			address = EEPROM_START_ADD;
		} else if (address == ADDRESS_MAGIC_FILE_NAME) {
			address = EEPROM_START_ADD - 32;
		} else if (address == ADDRESS_MAGIC_CONTINUE) {
			address = continue_address;
		} else if (address == ADDRESS_MAGIC_DEVINFO) {
			address = (uint32_t)(unsigned long)&devinfo;
		} else if (address < 1024) {
			/* 1024 以下的其它地址留给未来的 magic 值 */
			send_BAD_ACK();
			return;
		} else {
			/* 处理 128k flash 板的 ADDRESS_SHIFT，并补上 MCU flash 基址 */
			address = MCU_FLASH_START + (address << ADDRESS_SHIFT);
		}

		send_ACK();
		return;
	}

	if (cmd == CMD_SET_BUFFER) {
		/* 输入格式：CMD, 00 , 00 或 01(表示 256), buffer_size */
		len = 4;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}
		mark_serial_active();

		/* set buffer 命令不应答 */
		if (rxBuffer[2] == 0x01) {
			payload_buffer_size = 256;
		} else {
			payload_buffer_size = rxBuffer[3];
		}
		incoming_payload_no_command = 1;
		setReceive();
		return;
	}

	if (cmd == CMD_KEEP_ALIVE) {
		len = 2;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}
		mark_serial_active();

		serialwriteOneChar(0xC1);
		return;
	}

	if (cmd == CMD_ERASE_FLASH) {
		len = 2;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}
		if (!checkAddressWritable(address)) {
			send_BAD_ACK();
			return;
		}
		send_ACK();
		return;
	}

	if (cmd == CMD_READ_FLASH_SIL) {
		/* 读出 CMD_SET_ADDRESS 设好的地址内容 */
		uint16_t out_buffer_size;
		static uint8_t xdata read_data[256 + 3];	// 多 3 字节放 CRC 和 ACK
		uint16_t crc;

		len = 2;
		if (!checkCrc(rxBuffer, len)) {
			send_BAD_CRC_ACK();
			return;
		}
		mark_serial_active();

		if (address == 0) {
			/* 必须先发 SET_ADDRESS */
			send_BAD_ACK();
			return;
		}

		out_buffer_size = rxBuffer[1];
		if (out_buffer_size == 0) {
			out_buffer_size = 256;
		}

		memset(read_data, 0, sizeof(read_data));
		read_flash_bin(read_data, address, out_buffer_size);

		crc = crc16(read_data, out_buffer_size);
		read_data[out_buffer_size] = (uint8_t)(crc & 0xFF);
		read_data[out_buffer_size + 1] = (uint8_t)(crc >> 8);
		read_data[out_buffer_size + 2] = 0x30;
		sendString(read_data, out_buffer_size + 3);

		/* 允许客户端用 ADDRESS_MAGIC_CONTINUE 接着读下一段 */
		continue_address = address + out_buffer_size;
		/* 强制客户端每次都重新发 SET_ADDRESS */
		address = 0;

		return;
	}

	serialwriteOneChar(0xC1);	/* bad command message. */
	invalid_command++;
}

#ifdef SERIAL_STATS
/* stats for debugging serial protocol */
static struct {
	uint32_t no_idle;
	uint32_t no_start;
	uint32_t bad_start;
	uint32_t bad_stop;
	uint32_t good;
} stats;
#endif

/*
  read one byte from the input pin, 19200, not inverted, one stop bit

  return false if we can't get a byte, or the byte has bad framing
 */
static bool serialreadChar(void)
{
	int bits_to_read;
	uint16_t elapsed;

	rxbyte = 0;
	bl_timer_reset();

	/* 空闲为高，等它回到空闲态 */
	while (!gpio_read(input_port, input_pin)) {
		if (bl_timer_elapsed() > 20000U) {
			/*
			  20ms 收不到命令就认为应该去跑主固件，
			  invalid_command 101 会立刻触发跳转
			*/
			invalid_command = 101;
#ifdef SERIAL_STATS
			stats.no_idle++;
#endif
			return false;
		}
	}

	/* 等起始位前沿（低电平） */
	bl_timer_reset();
	while (gpio_read(input_port, input_pin)) {
		elapsed = bl_timer_elapsed();
		if (messagereceived && elapsed > 5 * BITTIME) {
			/* 等太久了，不允许字节之间出现长空隙 */
#ifdef SERIAL_STATS
			stats.no_start++;
#endif
			return false;
		}
	}

	/* 走到位中间采样 */
	delayMicroseconds(HALFBITTIME);
	if (gpio_read(input_port, input_pin)) {
		/* 起始位中间应该是低 */
#ifdef SERIAL_STATS
		stats.bad_start++;
#endif
		return false;
	}

	/* 采 8 个数据位 */
	bits_to_read = 0;
	while (bits_to_read < 8) {
		delayMicroseconds(BITTIME);
		/* gpio_read 展开成 sbit 位变量，不能直接移位，先转成 int */
		rxbyte = (uint8_t)(rxbyte | (uint8_t)(((int)gpio_read(input_port, input_pin)) << bits_to_read));
		bits_to_read++;
	}

	/* 走到停止位中间，顺便校验 */
	delayMicroseconds(BITTIME);
	if (!gpio_read(input_port, input_pin)) {
		/* 停止位应该是高 */
#ifdef SERIAL_STATS
		stats.bad_stop++;
#endif
		return false;
	}

	messagereceived = true;
	receiveByte = (char)rxbyte;
#ifdef SERIAL_STATS
	stats.good++;
#endif
	return true;
}

static void serialwriteChar(uint8_t dat)
{
	uint8_t bits_written;

	/* 起始位为低 */
	gpio_clear(input_port, input_pin);
	delayMicroseconds(BITTIME);

	bits_written = 0;
	while (bits_written < 8) {
		if (dat & 0x01) {
			gpio_set(input_port, input_pin);
		} else {
			gpio_clear(input_port, input_pin);
		}
		bits_written++;
		dat = (uint8_t)(dat >> 1);
		delayMicroseconds(BITTIME);
	}

	/* 停止位 */
	gpio_set(input_port, input_pin);

	/*
	  这里故意不延时整个停止位，交给 sendString() 补，
	  这样 ACK 发完立刻 setReceive() 时能尽快回到接收态。
	*/
}

static void sendString(uint8_t dat[], int length)
{
	int i;

	setTransmit();
	for (i = 0; i < length; i++) {
		serialwriteChar(dat[i]);
		/* 多字节发送时补上停止位延时 */
		delayMicroseconds(BITTIME);
	}
	setReceive();
}

static void receiveBuffer(void)
{
	uint16_t count = 0;
	uint32_t i;

	messagereceived = false;
	memset(rxBuffer, 0, sizeof(rxBuffer));

	setReceive();

	for (i = 0; i < sizeof(rxBuffer); i++) {
		if (!serialreadChar()) {
			break;
		}

		if (incoming_payload_no_command) {
			if (count == (uint16_t)(payload_buffer_size + 2U)) {
				break;
			}
			rxBuffer[i] = rxbyte;
			count++;
		} else {
			if (bl_timer_elapsed() > 250) {
				count = 0;
				break;
			} else {
				rxBuffer[i] = rxbyte;
				if (i == 257) {
					/* 攒够 100 次就会触发跳转，但下次 set address 会清零 */
					invalid_command += 20;
				}
			}
		}
	}

	if (messagereceived) {
		decodeInput();
	} else {
		invalid_command++;
	}
}

#ifdef UPDATE_EEPROM_ENABLE
static void update_EEPROM(void)
{
	static uint8_t xdata dat[EEPROM_MAX_SIZE];

	if (!bl_was_software_reset()) {
		/* 只在软件复位时更新版本号，降低掉电/打火把配置写坏的概率 */
		return;
	}

	read_flash_bin(dat, EEPROM_START_ADD, EEPROM_MAX_SIZE);
	if (BOOTLOADER_VERSION != dat[2]) {
		if (dat[2] == 0xFF || dat[2] == 0x00) {
			/* eeprom 还没写过，不动 */
			return;
		}

		dat[2] = BOOTLOADER_VERSION;

		/* save_flash_nolib 只在 512 边界擦除，按 256 分块升序写入：
		   块 0/2 触发擦除（各自覆盖自己的 256 字节），块 1/3 紧随其后写入 */
		{
			uint32_t remaining = EEPROM_MAX_SIZE;
			uint32_t addr = EEPROM_START_ADD;
			uint8_t *p = &dat[0];
			uint32_t chunk = 256;

			while (remaining > 0) {
				save_flash_nolib(p, chunk, addr);
				p += chunk;
				addr += chunk;
				remaining -= chunk;
			}
		}
	}
}
#endif /* UPDATE_EEPROM_ENABLE */

#define low_pin_count_threshold		450		/* 判定跳转到主固件的「低电平次数」阈值 */
#define pull_down_pin_count_interations 4000	/* 拉低阶段的放宽次数，给上电时信号为高的输入设备留宽限期 */

static void checkForSignal(void)
{
	uint16_t low_pin_count = 0;
	uint16_t i;

	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IPD);

	delayMicroseconds(500);

	for (i = 0; i < pull_down_pin_count_interations; i++) {
		if (!gpio_read(input_port, input_pin)) {
			low_pin_count++;
		}
		delayMicroseconds(10);
		if (low_pin_count > low_pin_count_threshold) {
			/* 阈值已超，提前结束 */
			break;
		}
	}
	if (low_pin_count > low_pin_count_threshold) {
		/* 被拉住且大多数时间都是低 → 跳应用 */
#if CHECK_SOFTWARE_RESET
		if (!bl_was_software_reset()) {
			jump();
		}
#else
		jump();
#endif
	}

	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IPU);

	delayMicroseconds(500);

	for (i = 0; i < 500; i++) {
		if (!gpio_read(input_port, input_pin)) {
			low_pin_count++;
		}
		delayMicroseconds(10);
	}
	if (low_pin_count == 0) {
		/* 上拉且历史全程为高 → 只留在 bootloader */
		return;
	}

	low_pin_count = 0;

	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IN_FLOATING);

	delayMicroseconds(500);

	for (i = 0; i < 500; i++) {
		if (!gpio_read(input_port, input_pin)) {
			low_pin_count++;
		}
		delayMicroseconds(10);
	}

	if (low_pin_count > 0) {
		/* 悬空且至少出现过一次低 → 跳应用 */
		jump();
	}
}

#ifdef BOOTLOADER_TEST_CLOCK
/*
  2ms 低 + 1ms 高，用于示波器核对时钟
 */
static void test_clock(void)
{
	setTransmit();

	while (1) {
		gpio_clear(input_port, input_pin);
		bl_timer_reset();
		while (bl_timer_elapsed() < 2000)
			;
		gpio_set(input_port, input_pin);
		bl_timer_reset();
		while (bl_timer_elapsed() < 1000)
			;
	}
}
#endif /* BOOTLOADER_TEST_CLOCK */

#ifdef BOOTLOADER_TEST_STRING
static void test_string(void)
{
	while (1) {
		delayMicroseconds(10000);
		sendString((const uint8_t *)"HELLO_WORLD", 11);
	}
}
#endif /* BOOTLOADER_TEST_STRING */

int main(void)
{
	bl_clock_config();
	bl_timer_init();
	bl_gpio_init();
	bl_led_init();
	bl_board_init();		/* 栅极驱动关断 + 三相高阻 */

	IAP_TPS = CPU_FREQUENCY_MHZ;

#ifdef BOOTLOADER_TEST_CLOCK
	test_clock();
#endif
#ifdef BOOTLOADER_TEST_STRING
	test_string();
#endif

	checkForSignal();

	gpio_mode_set(input_port, mode_set_pin, GPIO_Mode_IPU);

#ifdef USE_ADC_INPUT		/* go right to application */
	jump();
#endif

#ifdef UPDATE_EEPROM_ENABLE
	update_EEPROM();
#endif

	while (1) {
		receiveBuffer();
		if (invalid_command > 100) {
			jump();
		}
	}
}
