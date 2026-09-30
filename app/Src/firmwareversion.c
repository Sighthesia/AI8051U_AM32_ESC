/*
 * firmwareversion.c —— 往镜像里塞一个带 FILE_NAME 的符号
 *
 * 上游蓝本：docs/ref/AM32/Src/firmwareversion.c
 * 归属：代理 B（AM32 源移植层）。
 *
 * 上游原句：
 *     const char test[30] __attribute__((used)) = FILE_NAME;
 * `used` 是 GCC 的属性，作用是「即使没人引用也不许被链接器丢掉」。
 * C251 没有属性语法，本工程改用 `code` 存储类 + 非 static 声明：
 * 全局符号默认是 external linkage，LX51 只会丢掉**局部且未被引用**的段，
 * 外部符号会留在映像里，效果与 used 等价。
 *
 * FILE_NAME 来自 app/Inc/targets.h（"AM32REF_8051U"），
 * 也就是本固件的镜像标识 —— 配合调试控制台的 banner 用来分辨
 * 芯片里到底烧的是哪个 target。
 */
#include "targets.h"
#include "nstdint.h"

const char code test[30] = FILE_NAME;
