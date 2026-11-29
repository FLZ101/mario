#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <gui/font.h>

#define FONT_PATH "/usr/share/fonts/DejaVuSansMNerdFontMono-Regular.ttf"
#define TERMINAL_FONT_PATH "/usr/share/fonts/DejaVuSansMNerdFontMono-Regular.ttf"
#define CJK_FONT_PATH "/usr/share/fonts/SarasaGothicSC-Regular.ttf"
#define COLOR_EMOJI_FONT_PATH "/usr/share/fonts/NotoColorEmoji.ttf"
#define MONO_EMOJI_FONT_PATH "/usr/share/fonts/NotoEmoji-Regular.ttf"
#define LIGATURE_FONT_PATH "/usr/share/fonts/DejaVuSans.ttf"

static uint32_t hash_bytes(const uint8_t *bytes, size_t count)
{
	uint32_t hash = 2166136261u;

	for (size_t index = 0; index < count; index++)
		hash = (hash ^ bytes[index]) * 16777619u;
	return hash;
}

static uint64_t glyph_coverage(const gui_font_glyph *glyph)
{
	uint64_t coverage = 0;

	for (int row = 0; row < glyph->height; row++)
		for (int column = 0; column < glyph->width; column++) {
			int index = row * glyph->stride + column;

			coverage += glyph->color != NULL ?
				glyph->color[index] >> 24 : glyph->alpha[index];
		}
	return coverage;
}

static int font_glyph_advance(const char *path, uint32_t codepoint,
			      int pixel_height)
{
	FT_Library library;
	FT_Face face;
	FT_Pos advance;
	int result;

	assert(FT_Init_FreeType(&library) == 0);
	assert(FT_New_Face(library, path, 0, &face) == 0);
	assert(FT_Set_Pixel_Sizes(face, 0, (FT_UInt)pixel_height) == 0);
	assert(FT_Load_Char(face, codepoint,
		FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0);
	advance = face->glyph->advance.x;
	assert(advance >= 0);
	result = (int)((advance + 63) / 64);
	assert(FT_Done_Face(face) == 0);
	assert(FT_Done_FreeType(library) == 0);
	return result;
}

static void test_glyph_cache(gui_font *font)
{
	FT_Library library;
	FT_Face face;
	FT_ULong codepoint;
	FT_UInt glyph_index;
	gui_font_glyph glyph;
	const uint8_t *cached_alpha;
	int inserted = 0;

	assert(gui_font_get_glyph(font, 'A', &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.alpha != NULL);
	cached_alpha = glyph.alpha;
	assert(gui_font_get_glyph(font, 'A', &glyph));
	assert(glyph.alpha == cached_alpha);
	assert(gui_font_cache_count(font) == 1);

	assert(FT_Init_FreeType(&library) == 0);
	assert(FT_New_Face(library, FONT_PATH, 0, &face) == 0);
	codepoint = FT_Get_First_Char(face, &glyph_index);
	while (glyph_index && inserted <= GUI_FONT_CACHE_MAX) {
		assert(gui_font_get_glyph(font, codepoint, &glyph));
		inserted++;
		codepoint = FT_Get_Next_Char(face, codepoint, &glyph_index);
	}
	assert(inserted > GUI_FONT_CACHE_MAX);
	assert(gui_font_cache_count(font) == GUI_FONT_CACHE_MAX);
	assert(FT_Done_Face(face) == 0);
	assert(FT_Done_FreeType(library) == 0);
}

static void test_glyph_golden(gui_font *font)
{
	gui_font_glyph glyph;
	gui_surface *surface;
	uint32_t alpha_hash;
	int index;

	assert(gui_font_get_glyph(font, 'A', &glyph));
	alpha_hash = hash_bytes(glyph.alpha, (size_t)glyph.stride * glyph.height);
	assert(glyph.width == 10 && glyph.height == 12 && glyph.stride == 10);
	assert(glyph.advance == 10 && glyph.x_offset == 0 && glyph.y_offset == 12);
	assert(alpha_hash == 82655601u);

	surface = gui_surface_create(16, 16);
	assert(surface != NULL);
	gui_font_draw_glyph(surface, 1, 13, &glyph, 0x00ffffff);
	for (index = 0; index < surface->width * surface->height; index++)
		if (surface->pixels[index] != 0)
			break;
	assert(index < surface->width * surface->height);
	gui_surface_destroy(surface);
}

static void test_terminal_braille(void)
{
	gui_font *font = gui_font_load(TERMINAL_FONT_PATH, 14);
	gui_font_glyph letter, braille;

	assert(font != NULL);
	assert(gui_font_get_glyph(font, 'M', &letter));
	assert(gui_font_get_glyph(font, 0x28ff, &braille));
	assert(braille.width > 0 && braille.height > 0 && braille.alpha != NULL);
	assert(braille.advance == letter.advance);
	gui_font_destroy(font);
}

static void test_color_emoji_backend(void)
{
	FT_Library library;
	FT_Face face;
	FT_UInt glyph_index;
	FT_Error error;
	int selected_size = 0;

	assert(FT_Init_FreeType(&library) == 0);
	assert(FT_New_Face(library, COLOR_EMOJI_FONT_PATH, 0, &face) == 0);
	if (FT_Set_Pixel_Sizes(face, 0, 16) != 0) {
		assert(face->num_fixed_sizes > 0);
		assert(FT_Select_Size(face, selected_size) == 0);
	}
	glyph_index = FT_Get_Char_Index(face, 0x1f600);
	error = FT_Load_Glyph(face, glyph_index, FT_LOAD_NO_HINTING | FT_LOAD_COLOR);
	if (!FT_HAS_COLOR(face) || glyph_index == 0 || error != 0 ||
	    face->glyph->format != FT_GLYPH_FORMAT_BITMAP ||
	    face->glyph->bitmap.pixel_mode != FT_PIXEL_MODE_BGRA)
		fprintf(stderr, "gui-font: Noto Color Emoji load: color=%d glyph=%u error=%d format=%d mode=%d strikes=%d\n",
			FT_HAS_COLOR(face), glyph_index, error,
			face->glyph->format, face->glyph->bitmap.pixel_mode,
			face->num_fixed_sizes);
	assert(FT_HAS_COLOR(face));
	assert(glyph_index != 0 && error == 0);
	assert(face->glyph->format == FT_GLYPH_FORMAT_BITMAP);
	assert(face->glyph->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA);
	FT_Done_Face(face);
	FT_Done_FreeType(library);
}

static void test_fallback_glyphs(void)
{
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_glyph glyph, latin;
	gui_font_metrics metrics;
	gui_text_layout layout;
	int cjk_advance;

	assert(font != NULL);
	assert(gui_font_add_fallback(font, CJK_FONT_PATH));
	assert(gui_font_add_fallback(font, COLOR_EMOJI_FONT_PATH));
	assert(gui_font_add_fallback(font, MONO_EMOJI_FONT_PATH));
	assert(gui_font_get_glyph(font, 'M', &latin));
	assert(gui_font_get_glyph(font, 0x4e2d, &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.alpha != NULL);
	cjk_advance = font_glyph_advance(CJK_FONT_PATH, 0x4e2d, 16);
	assert(glyph.advance == cjk_advance);
	assert(gui_font_get_metrics(font, &metrics));
	assert(gui_text_measure("M中M", &metrics, gui_font_lookup, font, &layout));
	assert(layout.width == latin.advance * 2 + cjk_advance);
	assert(gui_font_get_glyph(font, 0x1f600, &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.color != NULL);
	assert(glyph.alpha == NULL);
	assert(glyph.advance > 0);
	assert(gui_font_get_glyph(font, 0x2615, &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.color != NULL);
	assert(glyph.alpha == NULL);
	assert(gui_text_codepoint_columns(0x2615) == 2);
	assert(gui_font_get_glyph(font, 0xfe0f, &glyph));
	assert(glyph.advance == 0 && glyph.alpha == NULL && glyph.color == NULL);
	assert(gui_font_add_fallback(font, TERMINAL_FONT_PATH));
	assert(gui_font_get_glyph(font, 0xe0b0, &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.alpha != NULL);
	gui_font_destroy(font);
}

static void test_monochrome_emoji_fallback(void)
{
	gui_font *font = gui_font_load(MONO_EMOJI_FONT_PATH, 16);
	gui_font_glyph glyph;

	assert(font != NULL);
	assert(gui_font_get_glyph(font, 0x1f600, &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.alpha != NULL);
	assert(glyph.color == NULL);
	gui_font_destroy(font);
}

static void test_color_emoji_render(void)
{
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_glyph glyph;
	gui_surface *surface;
	int colorful_pixel = 0;

	assert(font != NULL);
	assert(gui_font_get_glyph(font, 0x1f600, &glyph));
	assert(glyph.color != NULL && glyph.alpha == NULL);
	surface = gui_surface_create(glyph.width + 2, glyph.height + 2);
	assert(surface != NULL);
	gui_font_draw_glyph(surface, 1, glyph.y_offset + 1, &glyph, 0x00ff00ff);
	for (int index = 0; index < surface->width * surface->height; index++) {
		gui_color pixel = surface->pixels[index];
		int red = (pixel >> 16) & 0xff;
		int green = (pixel >> 8) & 0xff;
		int blue = pixel & 0xff;

		if ((pixel >> 24) != 0 && (red != green || green != blue)) {
			colorful_pixel = 1;
			break;
		}
	}
	assert(colorful_pixel);
	gui_surface_destroy(surface);
	gui_font_destroy(font);
}

static void test_color_emoji_variation_selector(void)
{
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_glyph glyph;
	gui_surface *surface;
	int colorful_pixel = 0;

	assert(font != NULL);
	assert(gui_font_get_glyph_variant(font, 0x2764, 0xfe0f, &glyph));
	assert(glyph.color != NULL && glyph.alpha == NULL);
	surface = gui_surface_create(glyph.width + 2, glyph.height + 2);
	assert(surface != NULL);
	gui_font_draw_text(surface, 1, glyph.y_offset + 1, font, "❤️", 0x00ffffff);
	for (int index = 0; index < surface->width * surface->height; index++) {
		gui_color pixel = surface->pixels[index];
		int red = (pixel >> 16) & 0xff;
		int green = (pixel >> 8) & 0xff;
		int blue = pixel & 0xff;

		if ((pixel >> 24) != 0 && (red != green || green != blue)) {
			colorful_pixel = 1;
			break;
		}
	}
	assert(colorful_pixel);
	gui_surface_destroy(surface);
	gui_font_destroy(font);
}

static void test_color_emoji_preference(void)
{
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_glyph glyph;

	assert(font != NULL);
	assert(gui_font_get_glyph(font, 0x2615, &glyph));
	assert(glyph.color != NULL && glyph.alpha == NULL);
	gui_font_set_color_emoji(font, 0);
	assert(gui_font_get_glyph(font, 0x2615, &glyph));
	assert(glyph.alpha != NULL && glyph.color == NULL);
	gui_font_set_color_emoji(font, 1);
	assert(gui_font_get_glyph(font, 0x2615, &glyph));
	assert(glyph.color != NULL && glyph.alpha == NULL);
	gui_font_destroy(font);
}

static void test_emoji_sequence_shaping(void)
{
	static const uint32_t woman_technologist[] = {
		0x1f469, 0x200d, 0x1f4bb,
	};
	static const uint32_t rainbow_flag[] = {
		0x1f3f3, 0xfe0f, 0x200d, 0x1f308,
	};
	static const uint32_t black_cat[] = {
		0x1f408, 0x200d, 0x2b1b,
	};
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_glyph glyph;

	assert(font != NULL);
	assert(gui_font_get_emoji_sequence(font, woman_technologist,
					   sizeof(woman_technologist) /
					   sizeof(woman_technologist[0]), &glyph));
	assert(glyph.color != NULL && glyph.advance > 0);
	assert(gui_font_get_emoji_sequence(font, rainbow_flag,
					   sizeof(rainbow_flag) /
					   sizeof(rainbow_flag[0]), &glyph));
	assert(glyph.color != NULL && glyph.advance > 0);
	assert(gui_font_get_emoji_sequence(font, black_cat,
					   sizeof(black_cat) / sizeof(black_cat[0]), &glyph));
	assert(glyph.color != NULL && glyph.advance > 0);
	gui_font_destroy(font);
}

static void test_standard_ligature_shaping(void)
{
	static const uint32_t fi[] = { 'f', 'i' };
	static const uint32_t ffi[] = { 'f', 'f', 'i' };
	gui_font *font = gui_font_load(LIGATURE_FONT_PATH, 16);
	gui_font_glyph glyph;

	assert(font != NULL);
	assert(!gui_font_get_ligature(font, fi, sizeof(fi) / sizeof(fi[0]), &glyph));
	gui_font_set_ligatures(font, 1);
	assert(gui_font_get_ligature(font, fi, sizeof(fi) / sizeof(fi[0]), &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.advance > 0);
	assert(gui_font_get_ligature(font, ffi, sizeof(ffi) / sizeof(ffi[0]), &glyph));
	assert(glyph.width > 0 && glyph.height > 0 && glyph.advance > 0);
	gui_font_destroy(font);
}

static void test_synthetic_bold(void)
{
	static const uint32_t codepoints[] = { 'A', 0x4e2d, 0x1f600 };
	gui_font *regular = gui_font_load(FONT_PATH, 16);
	gui_font *bold = gui_font_load_style(FONT_PATH, 16, 1);

	assert(regular != NULL && bold != NULL);
	for (size_t index = 0; index < sizeof(codepoints) / sizeof(codepoints[0]); index++) {
		gui_font_glyph regular_glyph, bold_glyph;

		assert(gui_font_get_glyph(regular, codepoints[index], &regular_glyph));
		assert(gui_font_get_glyph(bold, codepoints[index], &bold_glyph));
		assert(regular_glyph.advance == bold_glyph.advance);
		if (codepoints[index] == 0x1f600) {
			assert(regular_glyph.color != NULL && bold_glyph.color != NULL);
			assert(glyph_coverage(&bold_glyph) ==
			       glyph_coverage(&regular_glyph));
		} else {
			assert(glyph_coverage(&bold_glyph) >
			       glyph_coverage(&regular_glyph));
		}
	}
	gui_font_destroy(bold);
	gui_font_destroy(regular);
}

static void test_utf8_sample_render(void)
{
	static const uint32_t codepoints[] = {
		0x00e9, 0x4e2d, 0x1f600, 0x1f680, 0x03a9, 0x0416,
	};
	static const char sample[] = "café 中文 😀 🚀 Ελληνικά Русский";
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_surface *surface = gui_surface_create(512, 32);
	uint64_t ink_pixels = 0;

	assert(font != NULL && surface != NULL);
	for (size_t index = 0; index < sizeof(codepoints) / sizeof(codepoints[0]); index++) {
		gui_font_glyph glyph;

		assert(gui_font_get_glyph(font, codepoints[index], &glyph));
		assert(glyph_coverage(&glyph) > 0);
	}
	/* Render primary, CJK, and emoji faces together as one UTF-8 sample. */
	gui_font_draw_text(surface, 4, 24, font, sample, 0x00ffffff);
	for (int index = 0; index < surface->width * surface->height; index++)
		ink_pixels += surface->pixels[index] != 0;
	assert(ink_pixels > 0);
	gui_surface_destroy(surface);
	gui_font_destroy(font);
}

int main(void)
{
	gui_font *font = gui_font_load(FONT_PATH, 16);
	gui_font_metrics metrics;

	assert(font != NULL);
	assert(gui_font_get_metrics(font, &metrics));
	assert(metrics.ascent > 0 && metrics.descent <= 0);
	test_glyph_cache(font);
	test_glyph_golden(font);
	gui_font_destroy(font);
	puts("gui-font: cache ok");
	puts("gui-font: glyph ok");
	test_terminal_braille();
	puts("gui-font: terminal braille ok");
	test_color_emoji_backend();
	test_fallback_glyphs();
	puts("gui-font: CJK and emoji fallback ok");
	test_monochrome_emoji_fallback();
	puts("gui-font: monochrome emoji fallback ok");
	test_color_emoji_render();
	puts("gui-font: color emoji rendering ok");
	test_color_emoji_variation_selector();
	puts("gui-font: emoji variation selector rendering ok");
	test_color_emoji_preference();
	puts("gui-font: color and monochrome emoji preference ok");
	test_emoji_sequence_shaping();
	puts("gui-font: ZWJ emoji sequence shaping ok");
	test_standard_ligature_shaping();
	puts("gui-font: OpenType standard ligatures ok");
	test_synthetic_bold();
	puts("gui-font: synthetic bold ok");
	test_utf8_sample_render();
	puts("gui-font: UTF-8 sample render ok");
	return 0;
}
