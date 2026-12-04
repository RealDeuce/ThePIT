#ifndef PIT_PACKED_IO_H
#define PIT_PACKED_IO_H

#include <stdint.h>

/* Packed DOS records can place words at any byte offset. */
static inline void
write_le16(char *dst, uint16_t value)
{
	unsigned char *p = (unsigned char *)dst;
	p[0] = value;
	p[1] = value >> 8;
}

static inline void
write_le32(char *dst, uint32_t value)
{
	unsigned char *p = (unsigned char *)dst;
	p[0] = value;
	p[1] = value >> 8;
	p[2] = value >> 16;
	p[3] = value >> 24;
}

static inline uint16_t
read_le16(const char *src)
{
	const unsigned char *p = (const unsigned char *)src;
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t
read_le32(const char *src)
{
	const unsigned char *p = (const unsigned char *)src;
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
	    | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#endif
