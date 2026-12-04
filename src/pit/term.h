#ifndef _TERM_H_
#define _TERM_H_

#include <stddef.h>
#include <stdint.h>

uint16_t GET_CRC16(size_t len, const char *data);
void TEST_CRC16(void);

#endif
