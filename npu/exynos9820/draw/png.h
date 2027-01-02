/* SPDX-License-Identifier: GPL-3.0-or-later */
/* png.h: RGB as a PNG file in memory, not compressed: no library, and the picture's receiver is on the same phone */
#include <stdint.h>
#include <string.h>
static uint32_t png_crc(const uint8_t *p, size_t n) { static uint32_t t[256]; if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1; t[i] = c; } uint32_t c = ~0u; while (n--) c = t[(c ^ *p++) & 255] ^ c >> 8; return ~c; }
static uint8_t *png_32(uint8_t *o, uint32_t v) { for (int i = 3; i >= 0; i--) *o++ = (uint8_t)(v >> 8 * i); return o; }
static size_t png_size(int w, int h) { const size_t raw = ((size_t)w * 3 + 1) * (size_t)h; return 100 + raw + (raw / 65535 + 1) * 5; }
static size_t png(const uint8_t *rgb, int w, int h, uint8_t *out)
{
	uint8_t *o = out; memcpy(o, "\x89PNG\r\n\x1a\n", 8); o = png_32(o + 8, 13); uint8_t *c = o; memcpy(o, "IHDR", 4); o = png_32(png_32(o + 4, (uint32_t)w), (uint32_t)h); memcpy(o, "\x08\x02\0\0\0", 5); o += 5; o = png_32(o, png_crc(c, 17));
	uint8_t *len = o; o += 4; c = o; memcpy(o, "IDAT\x78\x01", 6); o += 6; const size_t line = (size_t)w * 3, raw = (line + 1) * (size_t)h; uint32_t a = 1, b = 0; size_t left = raw, at = 0;
	while (left) { const size_t n = left < 65535 ? left : 65535; left -= n; *o++ = !left; *o++ = (uint8_t)n; *o++ = (uint8_t)(n >> 8); *o++ = (uint8_t)~n; *o++ = (uint8_t)(~n >> 8); for (size_t i = 0; i < n; i++, at++) { const size_t x = at % (line + 1), y = at / (line + 1); const uint8_t v = x ? rgb[y * line + x - 1] : 0; *o++ = v; a += v; if (a >= 65521) a -= 65521; b += a; if (b >= 65521) b -= 65521; } }
	o = png_32(o, b << 16 | a); png_32(len, (uint32_t)(o - c - 4)); o = png_32(o, png_crc(c, (size_t)(o - c))); o = png_32(o, 0); memcpy(o, "IEND\xae\x42\x60\x82", 8); return (size_t)(o + 8 - out);
}
