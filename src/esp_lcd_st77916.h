#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  int cmd;
  const void *data;
  size_t data_bytes;
  unsigned int delay_ms;
} st77916_lcd_init_cmd_t;
#ifdef __cplusplus
}
#endif
