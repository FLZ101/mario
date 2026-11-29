#ifndef TERMINAL_CONFIG_H
#define TERMINAL_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#define TERMINAL_CONFIG_MAX_BYTES 65536U
#define TERMINAL_CONFIG_FONT_PATH_MAX 256U
#define TERMINAL_CONFIG_FONT_FALLBACK_MAX 5U
#define TERMINAL_CONFIG_DEFAULT_FONT_PATH \
	"/usr/share/fonts/DejaVuSansMNerdFontMono-Regular.ttf"

typedef struct {
	unsigned int font_size;
	unsigned int color_emoji;
	unsigned int font_ligatures;
	unsigned int line_height;
	unsigned int line_wrap;
	char font_path[TERMINAL_CONFIG_FONT_PATH_MAX];
	char font_fallback_paths[TERMINAL_CONFIG_FONT_FALLBACK_MAX][TERMINAL_CONFIG_FONT_PATH_MAX];
	unsigned int font_fallback_count;
	unsigned int padding;
	unsigned int opacity;
	uint32_t foreground;
	uint32_t background;
	uint32_t cursor;
	uint32_t palette[16];
} terminal_config;

extern const terminal_config terminal_config_default;

int terminal_config_parse(terminal_config *config, const char *contents, size_t bytes);
void terminal_config_load(terminal_config *config);

#endif
