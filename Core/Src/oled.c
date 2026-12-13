#include "main.h"
#include "oled.h"
#include "i2c_bus.h"
#include <string.h>

extern I2C_HandleTypeDef hi2c1;

#define OLED_ADDR 0x3C
#define OLED_W 128U
#define OLED_PAGES 8U

static uint8_t fb[OLED_W * OLED_PAGES];

static HAL_StatusTypeDef oled_write(uint8_t ctrl, const uint8_t *data, uint16_t len)
{
	uint8_t buf[129];

	if (len > 128U) return HAL_ERROR;

	buf[0] = ctrl;
	if (len != 0U && data != NULL)
		memcpy(buf + 1, data, len);

	return HAL_I2C_Master_Transmit(&hi2c1, (uint16_t)(OLED_ADDR << 1), buf, (uint16_t)(len + 1U), 100);
}

static const uint8_t oled_init_seq[] = {
	0xAE,
	0xD5, 0x80,
	0xA8, 0x3F,
	0xD3, 0x00,
	0x40,
	0x8D, 0x14,
	0x20, 0x00,
	0xA1,
	0xC8,
	0xDA, 0x12,
	0x81, 0xCF,
	0xD9, 0xF1,
	0xDB, 0x40,
	0xA4,
	0xA6,
	0xAF
};

void oled_init(void)
{
	i2c_bus_lock();
	oled_write(0x00, oled_init_seq, sizeof(oled_init_seq));
	i2c_bus_unlock();
}

static const uint8_t font5x7[128][5] = {
	['%'] = {0x62, 0x64, 0x08, 0x13, 0x23},
	['-'] = {0x08, 0x08, 0x08, 0x08, 0x08},
	['.'] = {0x00, 0x60, 0x60, 0x00, 0x00},
	['0'] = {0x3E, 0x51, 0x49, 0x45, 0x3E},
	['1'] = {0x00, 0x42, 0x7F, 0x40, 0x00},
	['2'] = {0x42, 0x61, 0x51, 0x49, 0x46},
	['3'] = {0x21, 0x41, 0x45, 0x4B, 0x31},
	['4'] = {0x18, 0x14, 0x12, 0x7F, 0x10},
	['5'] = {0x27, 0x45, 0x45, 0x45, 0x39},
	['6'] = {0x3C, 0x4A, 0x49, 0x49, 0x30},
	['7'] = {0x01, 0x71, 0x09, 0x05, 0x03},
	['8'] = {0x36, 0x49, 0x49, 0x49, 0x36},
	['9'] = {0x06, 0x49, 0x49, 0x29, 0x1E},
	['='] = {0x14, 0x14, 0x14, 0x14, 0x14},
	['A'] = {0x7E, 0x11, 0x11, 0x11, 0x7E},
	['B'] = {0x7F, 0x49, 0x49, 0x49, 0x36},
	['C'] = {0x3E, 0x41, 0x41, 0x41, 0x22},
	['D'] = {0x7F, 0x41, 0x41, 0x22, 0x1C},
	['E'] = {0x7F, 0x49, 0x49, 0x49, 0x41},
	['F'] = {0x7F, 0x09, 0x09, 0x09, 0x01},
	['G'] = {0x3E, 0x41, 0x49, 0x49, 0x7A},
	['H'] = {0x7F, 0x08, 0x08, 0x08, 0x7F},
	['I'] = {0x00, 0x41, 0x7F, 0x41, 0x00},
	['J'] = {0x20, 0x40, 0x41, 0x3F, 0x01},
	['K'] = {0x7F, 0x08, 0x14, 0x22, 0x41},
	['L'] = {0x7F, 0x40, 0x40, 0x40, 0x40},
	['M'] = {0x7F, 0x02, 0x0C, 0x02, 0x7F},
	['N'] = {0x7F, 0x04, 0x08, 0x10, 0x7F},
	['O'] = {0x3E, 0x41, 0x41, 0x41, 0x3E},
	['P'] = {0x7F, 0x09, 0x09, 0x09, 0x06},
	['Q'] = {0x3E, 0x41, 0x51, 0x21, 0x5E},
	['R'] = {0x7F, 0x09, 0x19, 0x29, 0x46},
	['S'] = {0x46, 0x49, 0x49, 0x49, 0x31},
	['T'] = {0x01, 0x01, 0x7F, 0x01, 0x01},
	['U'] = {0x3F, 0x40, 0x40, 0x40, 0x3F},
	['V'] = {0x1F, 0x20, 0x40, 0x20, 0x1F},
	['W'] = {0x3F, 0x40, 0x38, 0x40, 0x3F},
	['X'] = {0x63, 0x14, 0x08, 0x14, 0x63},
	['Y'] = {0x07, 0x08, 0x70, 0x08, 0x07},
	['Z'] = {0x61, 0x51, 0x49, 0x45, 0x43},
};

//spread the 4 low bits of nibble into 8 bits, each bit doubled: 0b0101 -> 0b00110011
static uint8_t spread4(uint8_t nibble)
{
	uint8_t out = 0;

	for (uint8_t i = 0; i < 4U; i++)
	{
		if (nibble & (1U << i))
			out |= (uint8_t)(3U << (2U * i)); //bit i becomes bits 2i and 2i+1
	}
	return out;
}

void oled_clear(void)
{
	memset(fb, 0, sizeof(fb));
}

void oled_text(uint8_t x, uint8_t y, const char *s)
{
	uint8_t page = (uint8_t)(y / 8U);

	if (page >= OLED_PAGES || s == NULL) return;

	while (*s != '\0' && x < (OLED_W - 6U))
		{
			char c = *s++;
			if (c >= 'a' && c <= 'z') c = (char)(c - 32);

			const uint8_t *g = font5x7[(uint8_t)c];
			for (uint8_t col = 0; col < 5U; col++)
				fb[(uint16_t)page * OLED_W + x++] = g[col];
			fb[(uint16_t)page * OLED_W + x++] = 0x00;
		}
}

//like oled_text, but every pixel is a 2x2 block. y must be a multiple of 8 and uses page y/8 and the next page.
void oled_text2x(uint8_t x, uint8_t y, const char *s)
{
	uint8_t page = (uint8_t)(y / 8U);

	if (page >= (OLED_PAGES - 1U) || s == NULL) //needs this page and the next
		return;

	while (*s != '\0' && x <= (OLED_W - 12U)) //a doubled cell is 10 columns + 2 gap = 12; it fits while x + 12 <= 128
	{
		char c = *s++;
		if (c >= 'a' && c <= 'z')
			c = (char)(c - 32);

		const uint8_t *g = font5x7[(uint8_t)c];
		for (uint8_t col = 0; col < 5U; col++)
		{
			uint8_t upper = spread4(g[col] & 0x0FU);         //source rows 0..3 -> output rows 0..7
			uint8_t lower = spread4((uint8_t)(g[col] >> 4)); //source rows 4..7 -> output rows 8..15

			for (uint8_t dup = 0; dup < 2U; dup++)           //each column twice: 2x wide
			{
				fb[(uint16_t)page * OLED_W + x] = upper;
				fb[(uint16_t)(page + 1U) * OLED_W + x] = lower;
				x++;
			}
		}

		for (uint8_t dup = 0; dup < 2U; dup++)               //2-column gap, in both pages
		{
			fb[(uint16_t)page * OLED_W + x] = 0x00;
			fb[(uint16_t)(page + 1U) * OLED_W + x] = 0x00;
			x++;
		}
	}
}

void oled_flush(void)
{
	for (uint8_t page = 0; page < OLED_PAGES; page++)
	{
		uint8_t window[6] = { 0x21, 0x00, 0x7F, 0x22, page, page };

		i2c_bus_lock();
		oled_write(0x00, window, sizeof(window));
		oled_write(0x40, &fb[(uint16_t)page * OLED_W], OLED_W);
		i2c_bus_unlock();
	}
}











