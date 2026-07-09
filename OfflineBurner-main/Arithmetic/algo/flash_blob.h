#ifndef __FLASH_BLOB_H__
#define __FLASH_BLOB_H__

#include <stdint.h>

typedef struct {
    uint32_t breakpoint;      // 断点地址 (算法起始+1，Thumb模式)
    uint32_t static_base;     // 静态数据基址
    uint32_t stack_pointer;   // 栈指针地址
} program_syscall_t;

#endif
