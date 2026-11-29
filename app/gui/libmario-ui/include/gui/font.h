#ifndef GUI_FONT_H
#define GUI_FONT_H

#include <stddef.h>
#include <stdint.h>

#include <gui/surface.h>
#include <gui/text.h>

#define GUI_FONT_CACHE_MAX 2048
#define GUI_FONT_PATH_MAX 256
#define GUI_FONT_USER_FALLBACK_MAX 5
#define GUI_FONT_FALLBACK_MAX (GUI_FONT_USER_FALLBACK_MAX + 3)
#define GUI_FONT_SEQUENCE_MAX 16U

typedef struct gui_font gui_font;

typedef struct {
	uint16_t width;
	uint16_t height;
	uint16_t stride;
	const uint8_t *alpha;
	const gui_color *color;
	int advance;
	int x_offset;
	int y_offset;
} gui_font_glyph;

gui_font *gui_font_load(const char *path, int pixel_height);
gui_font *gui_font_load_style(const char *path, int pixel_height, int bold);
/* Sets the preferred fallback for default emoji; VS16 still requests color. */
void gui_font_set_color_emoji(gui_font *font, int enabled);
void gui_font_set_ligatures(gui_font *font, int enabled);
int gui_font_resolve_family(const char *family, char *path, size_t path_size);
/* Primary font settings fall back to the caller's bundled default font. */
int gui_font_resolve_family_or_fallback(const char *family,
					const char *fallback_path, char *path,
					size_t path_size);
/* User fallbacks are tried in insertion order before built-in system fallbacks. */
int gui_font_add_fallback(gui_font *font, const char *path);
void gui_font_destroy(gui_font *font);
int gui_font_get_metrics(const gui_font *font, gui_font_metrics *metrics);
int gui_font_get_glyph(gui_font *font, uint32_t codepoint,
		       gui_font_glyph *glyph);
int gui_font_get_glyph_variant(gui_font *font, uint32_t codepoint,
			       uint32_t variation_selector,
			       gui_font_glyph *glyph);
int gui_font_get_emoji_sequence(gui_font *font, const uint32_t *codepoints,
				size_t codepoint_count, gui_font_glyph *glyph);
/* Uses the OpenType `liga` feature only when ligatures are enabled on the font. */
int gui_font_get_ligature(gui_font *font, const uint32_t *codepoints,
			  size_t codepoint_count, gui_font_glyph *glyph);
int gui_font_lookup(void *context, uint32_t codepoint,
		    gui_glyph_metrics *metrics);
int gui_font_cache_count(const gui_font *font);
void gui_font_draw_glyph(gui_surface *surface, int x, int baseline,
			 const gui_font_glyph *glyph, gui_color color);
void gui_font_draw_text(gui_surface *surface, int x, int baseline,
			gui_font *font, const char *text, gui_color color);

#endif
