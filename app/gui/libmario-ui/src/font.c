#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H

#include <gui/font.h>

#define GUI_FONT_FILE_MAX (16 * 1024 * 1024)
#define GUI_FONT_FALLBACK_FILE_MAX (32 * 1024 * 1024)

#define GUI_FONT_COLOR_EMOJI_PATH "/usr/share/fonts/NotoColorEmoji.ttf"
#define GUI_FONT_MONO_EMOJI_PATH "/usr/share/fonts/NotoEmoji-Regular.ttf"
#define GUI_FONT_CJK_PATH "/usr/share/fonts/SarasaGothicSC-Regular.ttf"

static const uint8_t gui_cp437_fallback_rows[16] = {
	0x3c, 0x42, 0x02, 0x04, 0x08, 0x10, 0x10, 0x00,
	0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

typedef struct {
	char *path;
	FT_Face face;
	uint32_t scale_x_numerator;
	uint32_t scale_x_denominator;
	uint32_t scale_y_numerator;
	uint32_t scale_y_denominator;
	int load_attempted;
} gui_font_fallback;

typedef struct {
	uint32_t codepoint;
	uint32_t variation_selector;
	uint64_t sequence_hash;
	uint8_t color_emoji;
	uint8_t is_sequence;
	uint8_t is_ligature;
	uint8_t *alpha;
	gui_color *color;
	uint16_t width;
	uint16_t height;
	uint16_t stride;
	int advance;
	int x_offset;
	int y_offset;
	unsigned long used;
	int valid;
} gui_font_cache_entry;

struct gui_font {
	FT_Library library;
	FT_Face face;
	uint8_t *file_data;
	gui_font_metrics metrics;
	gui_font_cache_entry cache[GUI_FONT_CACHE_MAX];
	gui_font_fallback fallbacks[GUI_FONT_FALLBACK_MAX];
	unsigned long clock;
	int cache_count;
	int fallback_count;
	int user_fallback_count;
	int pixel_height;
	int bold;
	int color_emoji;
	int ligatures;
	uint8_t *gsub_data;
	size_t gsub_size;
	int gsub_load_attempted;
};

static int gui_ft_ceil(FT_Pos value)
{
	if (value < 0)
		return (int)(value / 64);
	return (int)((value + 63) / 64);
}

static int gui_ft_floor(FT_Pos value)
{
	if (value >= 0)
		return (int)(value / 64);
	return -(int)((-value + 63) / 64);
}

static int gui_font_read_file(const char *path, uint8_t **file_data,
			      size_t *file_size)
{
	struct stat statbuf;
	uint8_t *data;
	int fd;
	size_t offset = 0;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	if (fstat(fd, &statbuf) || statbuf.st_size <= 0 ||
	    statbuf.st_size > GUI_FONT_FILE_MAX) {
		close(fd);
		return 0;
	}
	data = malloc((size_t)statbuf.st_size);
	if (data == NULL) {
		close(fd);
		return 0;
	}
	while (offset < (size_t)statbuf.st_size) {
		ssize_t result = read(fd, data + offset,
				      (size_t)statbuf.st_size - offset);

		if (result > 0) {
			offset += (size_t)result;
			continue;
		}
		if (result == -1 && errno == EINTR)
			continue;
		free(data);
		close(fd);
		return 0;
	}
	if (close(fd)) {
		free(data);
		return 0;
	}
	*file_data = data;
	*file_size = offset;
	return 1;
}

static void gui_font_set_metrics(gui_font *font)
{
	FT_Size_Metrics metrics = font->face->size->metrics;
	int height;

	font->metrics.ascent = gui_ft_ceil(metrics.ascender);
	font->metrics.descent = gui_ft_floor(metrics.descender);
	height = gui_ft_ceil(metrics.height);
	font->metrics.line_gap = height -
		(font->metrics.ascent - font->metrics.descent);
	if (font->metrics.line_gap < 0)
		font->metrics.line_gap = 0;
	font->metrics.underline_position = gui_ft_floor(FT_MulFix(
		font->face->underline_position, metrics.y_scale));
	font->metrics.underline_thickness = gui_ft_ceil(FT_MulFix(
		font->face->underline_thickness, metrics.y_scale));
}

gui_font *gui_font_load_style(const char *path, int pixel_height, int bold)
{
	static const char *const fallback_paths[] = {
		GUI_FONT_COLOR_EMOJI_PATH,
		GUI_FONT_MONO_EMOJI_PATH,
		GUI_FONT_CJK_PATH,
	};
	gui_font *font;
	size_t file_size;

	if (path == NULL || pixel_height <= 0)
		return NULL;
	font = calloc(1, sizeof(*font));
	if (font == NULL)
		return NULL;
	if (!gui_font_read_file(path, &font->file_data, &file_size) ||
	    FT_Init_FreeType(&font->library) ||
	    FT_New_Memory_Face(font->library, font->file_data, file_size, 0,
			       &font->face) ||
	    FT_Set_Pixel_Sizes(font->face, 0, (FT_UInt)pixel_height)) {
		gui_font_destroy(font);
		return NULL;
	}
	font->pixel_height = pixel_height;
	font->bold = bold != 0;
	font->color_emoji = 1;
	gui_font_set_metrics(font);
	for (size_t index = 0; index < sizeof(fallback_paths) / sizeof(fallback_paths[0]); index++) {
		gui_font_fallback *fallback = &font->fallbacks[font->fallback_count];
		size_t length = strlen(fallback_paths[index]);

		fallback->path = malloc(length + 1);
		if (fallback->path == NULL)
			continue;
		memcpy(fallback->path, fallback_paths[index], length + 1);
		font->fallback_count++;
	}
	return font;
}

gui_font *gui_font_load(const char *path, int pixel_height)
{
	return gui_font_load_style(path, pixel_height, 0);
}

void gui_font_set_color_emoji(gui_font *font, int enabled)
{
	if (font != NULL)
		font->color_emoji = enabled != 0;
}

void gui_font_set_ligatures(gui_font *font, int enabled)
{
	if (font != NULL)
		font->ligatures = enabled != 0;
}

int gui_font_add_fallback(gui_font *font, const char *path)
{
	gui_font_fallback fallback = { 0 };
	size_t length;

	if (font == NULL || path == NULL || *path == '\0')
		return 0;
	for (int index = 0; index < font->fallback_count; index++) {
		if (!strcmp(font->fallbacks[index].path, path)) {
			if (index >= font->user_fallback_count &&
			    font->user_fallback_count < GUI_FONT_USER_FALLBACK_MAX) {
				fallback = font->fallbacks[index];
				memmove(&font->fallbacks[font->user_fallback_count + 1],
					&font->fallbacks[font->user_fallback_count],
					(size_t)(index - font->user_fallback_count) *
					sizeof(font->fallbacks[0]));
				font->fallbacks[font->user_fallback_count++] = fallback;
			}
			return 1;
		}
	}
	if (font->user_fallback_count >= GUI_FONT_USER_FALLBACK_MAX)
		return 0;
	if (font->fallback_count >= GUI_FONT_FALLBACK_MAX)
		return 0;
	length = strlen(path);
	fallback.path = malloc(length + 1);
	if (fallback.path == NULL)
		return 0;
	memcpy(fallback.path, path, length + 1);
	memmove(&font->fallbacks[font->user_fallback_count + 1],
		&font->fallbacks[font->user_fallback_count],
		(size_t)(font->fallback_count - font->user_fallback_count) *
		sizeof(font->fallbacks[0]));
	font->fallbacks[font->user_fallback_count] = fallback;
	font->fallback_count++;
	font->user_fallback_count++;
	return 1;
}

static FT_Face gui_font_fallback_face(gui_font *font,
				     gui_font_fallback *fallback)
{
	struct stat statbuf;
	int selected_size = -1;
	int64_t closest_distance = INT64_MAX;

	if (fallback->load_attempted)
		return fallback->face;
	fallback->load_attempted = 1;
	if (stat(fallback->path, &statbuf) || !S_ISREG(statbuf.st_mode) ||
	    statbuf.st_size <= 0 || statbuf.st_size > GUI_FONT_FALLBACK_FILE_MAX ||
	    FT_New_Face(font->library, fallback->path, 0, &fallback->face)) {
		if (fallback->face != NULL) {
			FT_Done_Face(fallback->face);
			fallback->face = NULL;
		}
		return NULL;
	}
	fallback->scale_x_numerator = 1;
	fallback->scale_x_denominator = 1;
	fallback->scale_y_numerator = 1;
	fallback->scale_y_denominator = 1;
	if (FT_Set_Pixel_Sizes(fallback->face, 0,
			       (FT_UInt)font->pixel_height) == 0)
		return fallback->face;
	for (int index = 0; index < fallback->face->num_fixed_sizes; index++) {
		int64_t distance = fallback->face->available_sizes[index].y_ppem -
			(int64_t)font->pixel_height * 64;

		if (distance < 0)
			distance = -distance;
		if (distance < closest_distance) {
			closest_distance = distance;
			selected_size = index;
		}
	}
	if (selected_size < 0 || FT_Select_Size(fallback->face, selected_size)) {
		FT_Done_Face(fallback->face);
		fallback->face = NULL;
		return NULL;
	}
	{
		FT_Bitmap_Size *strike =
			&fallback->face->available_sizes[selected_size];
		uint32_t target_ppem = (uint32_t)font->pixel_height * 64;

		fallback->scale_x_numerator = target_ppem;
		fallback->scale_x_denominator = strike->x_ppem > 0 ?
			(uint32_t)strike->x_ppem : (uint32_t)strike->y_ppem;
		fallback->scale_y_numerator = target_ppem;
		fallback->scale_y_denominator = strike->y_ppem > 0 ?
			(uint32_t)strike->y_ppem : (uint32_t)strike->x_ppem;
		if (!fallback->scale_x_denominator ||
		    !fallback->scale_y_denominator) {
			FT_Done_Face(fallback->face);
			fallback->face = NULL;
			return NULL;
		}
	}
	return fallback->face;
}

void gui_font_destroy(gui_font *font)
{
	if (font == NULL)
		return;
	for (int index = 0; index < GUI_FONT_CACHE_MAX; index++)
		free(font->cache[index].alpha);
	for (int index = 0; index < GUI_FONT_CACHE_MAX; index++)
		free(font->cache[index].color);
	for (int index = 0; index < font->fallback_count; index++) {
		if (font->fallbacks[index].face != NULL)
			FT_Done_Face(font->fallbacks[index].face);
		free(font->fallbacks[index].path);
	}
	if (font->face != NULL)
		FT_Done_Face(font->face);
	if (font->library != NULL)
		FT_Done_FreeType(font->library);
	free(font->gsub_data);
	free(font->file_data);
	free(font);
}

int gui_font_get_metrics(const gui_font *font, gui_font_metrics *metrics)
{
	if (font == NULL || metrics == NULL)
		return 0;
	*metrics = font->metrics;
	return 1;
}

static gui_font_cache_entry *gui_font_find_entry(gui_font *font,
						  uint32_t codepoint,
						  uint32_t variation_selector)
{
	for (int index = 0; index < GUI_FONT_CACHE_MAX; index++)
		if (font->cache[index].valid && !font->cache[index].is_sequence &&
		    !font->cache[index].is_ligature &&
		    font->cache[index].codepoint == codepoint &&
		    font->cache[index].variation_selector == variation_selector &&
		    font->cache[index].color_emoji == font->color_emoji)
			return &font->cache[index];
	return NULL;
}

static gui_font_cache_entry *gui_font_new_entry(gui_font *font)
{
	gui_font_cache_entry *entry = NULL;

	if (font->cache_count < GUI_FONT_CACHE_MAX)
		entry = &font->cache[font->cache_count];
	else {
		for (int index = 0; index < GUI_FONT_CACHE_MAX; index++)
			if (entry == NULL || font->cache[index].used < entry->used)
				entry = &font->cache[index];
		free(entry->alpha);
		free(entry->color);
	}
	memset(entry, 0, sizeof(*entry));
	return entry;
}

static uint16_t gui_font_scaled_dimension(unsigned int dimension,
					 uint32_t numerator,
					 uint32_t denominator)
{
	uint64_t scaled;

	if (dimension == 0)
		return 0;
	if (!denominator)
		return 0;
	scaled = ((uint64_t)dimension * numerator + denominator / 2) /
		denominator;
	if (scaled == 0)
		scaled = 1;
	if (scaled > UINT16_MAX)
		return 0;
	return (uint16_t)scaled;
}

static int gui_font_rasterize_glyph_index(FT_Face face, FT_UInt glyph_index,
					 int bold,
					 uint32_t scale_x_numerator,
					 uint32_t scale_x_denominator,
					 uint32_t scale_y_numerator,
					 uint32_t scale_y_denominator,
					 gui_font_cache_entry *entry);

static int gui_font_scaled_offset(int offset, uint32_t numerator,
				  uint32_t denominator)
{
	int64_t scaled = (int64_t)offset * numerator;

	if (scaled < 0)
		return (int)-((-scaled + denominator / 2) / denominator);
	return (int)((scaled + denominator / 2) / denominator);
}

static uint8_t gui_font_bitmap_sample(const FT_Bitmap *bitmap,
				     size_t pixel_size, int channel,
				     unsigned int x0, unsigned int x1,
				     unsigned int y0, unsigned int y1,
				     uint32_t x_fraction,
				     uint32_t y_fraction)
{
	uint64_t top_left = bitmap->buffer[(size_t)y0 * bitmap->pitch +
		(size_t)x0 * pixel_size + channel];
	uint64_t top_right = bitmap->buffer[(size_t)y0 * bitmap->pitch +
		(size_t)x1 * pixel_size + channel];
	uint64_t bottom_left = bitmap->buffer[(size_t)y1 * bitmap->pitch +
		(size_t)x0 * pixel_size + channel];
	uint64_t bottom_right = bitmap->buffer[(size_t)y1 * bitmap->pitch +
		(size_t)x1 * pixel_size + channel];
	uint64_t x_inverse = 65536 - x_fraction;
	uint64_t y_inverse = 65536 - y_fraction;
	uint64_t value = top_left * x_inverse * y_inverse +
		top_right * x_fraction * y_inverse +
		bottom_left * x_inverse * y_fraction +
		bottom_right * x_fraction * y_fraction;

	return (uint8_t)((value + (UINT64_C(1) << 31)) >> 32);
}

static void gui_font_bitmap_axis(unsigned int position,
				 unsigned int output_size,
				 unsigned int source_size,
				 unsigned int *first,
				 unsigned int *second,
				 uint32_t *fraction)
{
	uint64_t fixed = (((uint64_t)position * 2 + 1) * source_size << 15) /
		output_size;
	uint64_t maximum = (uint64_t)(source_size - 1) << 16;

	if (fixed > 32768)
		fixed -= 32768;
	else
		fixed = 0;
	if (fixed > maximum)
		fixed = maximum;
	*first = (unsigned int)(fixed >> 16);
	*second = *first + 1 < source_size ? *first + 1 : *first;
	*fraction = (uint32_t)(fixed & 0xffff);
}

static int gui_font_rasterize(FT_Face face, uint32_t codepoint,
			      uint32_t variation_selector, int bold,
			      uint32_t scale_x_numerator,
			      uint32_t scale_x_denominator,
			      uint32_t scale_y_numerator,
			      uint32_t scale_y_denominator,
			      gui_font_cache_entry *entry)
{
	FT_UInt glyph_index = variation_selector != 0 ?
		FT_Face_GetCharVariantIndex(face, codepoint, variation_selector) :
		FT_Get_Char_Index(face, codepoint);

	if (!glyph_index)
		return 0;
	if (!gui_font_rasterize_glyph_index(face, glyph_index, bold,
					    scale_x_numerator,
					    scale_x_denominator,
					    scale_y_numerator,
					    scale_y_denominator, entry))
		return 0;
	entry->codepoint = codepoint;
	entry->variation_selector = variation_selector;
	return 1;
}

static int gui_font_rasterize_glyph_index(FT_Face face, FT_UInt glyph_index,
					 int bold,
					 uint32_t scale_x_numerator,
					 uint32_t scale_x_denominator,
					 uint32_t scale_y_numerator,
					 uint32_t scale_y_denominator,
					 gui_font_cache_entry *entry)
{
	FT_Bitmap *bitmap;
	FT_GlyphSlot slot;
	FT_Int32 load_flags;
	FT_Pos advance;
	FT_Pos embolden_strength;
	uint16_t output_width;
	uint16_t output_height;
	size_t pixel_size;
	size_t bytes;

	load_flags = FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP;
	if (FT_HAS_COLOR(face))
		load_flags = FT_LOAD_NO_HINTING | FT_LOAD_COLOR;
	if (glyph_index == 0 || FT_Load_Glyph(face, glyph_index, load_flags))
		return 0;
	slot = face->glyph;
	advance = slot->advance.x;
	if (bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) {
		embolden_strength = (FT_Pos)face->size->metrics.x_ppem * 0x0aaa / 1024;
		if (FT_Outline_EmboldenXY(&slot->outline, embolden_strength,
					   embolden_strength))
			return 0;
	}
	if (slot->format != FT_GLYPH_FORMAT_BITMAP &&
	    FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL))
		return 0;
	bitmap = &slot->bitmap;
	if ((bitmap->pixel_mode != FT_PIXEL_MODE_GRAY &&
	     bitmap->pixel_mode != FT_PIXEL_MODE_BGRA) ||
	    bitmap->width > UINT16_MAX || bitmap->rows > UINT16_MAX ||
	    bitmap->pitch < 0 ||
	    (bitmap->rows != 0 && (size_t)bitmap->width > SIZE_MAX / bitmap->rows))
		return 0;
	output_width = gui_font_scaled_dimension(bitmap->width,
		scale_x_numerator, scale_x_denominator);
	output_height = gui_font_scaled_dimension(bitmap->rows,
		scale_y_numerator, scale_y_denominator);
	if ((bitmap->width && !output_width) || (bitmap->rows && !output_height))
		return 0;
	bytes = (size_t)output_width * output_height;
	pixel_size = bitmap->pixel_mode == FT_PIXEL_MODE_BGRA ?
		sizeof(*entry->color) : sizeof(*entry->alpha);
	if ((size_t)output_width > SIZE_MAX / pixel_size ||
	    (size_t)bitmap->pitch < (size_t)bitmap->width * pixel_size ||
	    bytes > SIZE_MAX / pixel_size ||
	    (bitmap->rows != 0 &&
	     (size_t)bitmap->pitch > SIZE_MAX / bitmap->rows))
		return 0;
	bytes *= pixel_size;
	if (bytes) {
		if (bitmap->pixel_mode == FT_PIXEL_MODE_BGRA) {
			entry->color = malloc(bytes);
			if (entry->color == NULL)
				return 0;
			for (unsigned int row = 0; row < output_height; row++) {
				unsigned int source_y0, source_y1;
				uint32_t fraction_y;
				gui_color *destination = entry->color +
					(size_t)row * output_width;

				gui_font_bitmap_axis(row, output_height, bitmap->rows,
					&source_y0, &source_y1, &fraction_y);
				for (unsigned int column = 0; column < output_width; column++) {
					unsigned int source_x0, source_x1;
					uint32_t fraction_x;
					uint8_t pixel[4];

					gui_font_bitmap_axis(column, output_width, bitmap->width,
						&source_x0, &source_x1, &fraction_x);
					for (int channel = 0; channel < 4; channel++)
						pixel[channel] = gui_font_bitmap_sample(bitmap, 4,
							channel, source_x0, source_x1,
							source_y0, source_y1,
							fraction_x, fraction_y);
					/* Resampling keeps FreeType's premultiplied BGRA channels intact. */
					destination[column] = (gui_color)pixel[3] << 24 |
						(gui_color)pixel[2] << 16 |
						(gui_color)pixel[1] << 8 | pixel[0];
				}
			}
		} else {
			entry->alpha = malloc(bytes);
			if (entry->alpha == NULL)
				return 0;
			for (unsigned int row = 0; row < output_height; row++) {
				unsigned int source_y0, source_y1;
				uint32_t fraction_y;

				gui_font_bitmap_axis(row, output_height, bitmap->rows,
					&source_y0, &source_y1, &fraction_y);
				for (unsigned int column = 0; column < output_width; column++) {
					unsigned int source_x0, source_x1;
					uint32_t fraction_x;

					gui_font_bitmap_axis(column, output_width, bitmap->width,
						&source_x0, &source_x1, &fraction_x);
					entry->alpha[(size_t)row * output_width + column] =
						gui_font_bitmap_sample(bitmap, 1, 0,
							source_x0, source_x1, source_y0,
							source_y1, fraction_x, fraction_y);
				}
			}
		}
	}
	entry->width = output_width;
	entry->height = output_height;
	entry->stride = output_width;
	entry->advance = gui_font_scaled_offset(gui_ft_ceil(advance),
		scale_x_numerator, scale_x_denominator);
	entry->x_offset = gui_font_scaled_offset(slot->bitmap_left,
		scale_x_numerator, scale_x_denominator);
	entry->y_offset = gui_font_scaled_offset(slot->bitmap_top,
		scale_y_numerator, scale_y_denominator);
	entry->valid = 1;
	return 1;
}

static void gui_font_copy_glyph(const gui_font_cache_entry *entry,
				gui_font_glyph *glyph)
{
	glyph->width = entry->width;
	glyph->height = entry->height;
	glyph->stride = entry->stride;
	glyph->alpha = entry->alpha;
	glyph->color = entry->color;
	glyph->advance = entry->advance;
	glyph->x_offset = entry->x_offset;
	glyph->y_offset = entry->y_offset;
}

static int gui_font_is_variation_selector(uint32_t codepoint)
{
	return (codepoint >= 0xfe00 && codepoint <= 0xfe0f) ||
		(codepoint >= 0xe0100 && codepoint <= 0xe01ef);
}

static int gui_font_read_u16(const uint8_t *data, size_t size, size_t offset,
			     uint16_t *value)
{
	if (offset > size || size - offset < 2)
		return 0;
	*value = (uint16_t)((uint16_t)data[offset] << 8 | data[offset + 1]);
	return 1;
}

static int gui_font_read_u32(const uint8_t *data, size_t size, size_t offset,
			     uint32_t *value)
{
	if (offset > size || size - offset < 4)
		return 0;
	*value = (uint32_t)data[offset] << 24 |
		(uint32_t)data[offset + 1] << 16 |
		(uint32_t)data[offset + 2] << 8 | data[offset + 3];
	return 1;
}

static int gui_font_gsub_coverage_index(const uint8_t *table, size_t size,
					 size_t offset, FT_UInt glyph,
					 uint16_t *index)
{
	uint16_t format;
	uint16_t count;

	if (!gui_font_read_u16(table, size, offset, &format))
		return 0;
	if (format == 1) {
		if (!gui_font_read_u16(table, size, offset + 2, &count) ||
		    offset > size || size - offset < 4 + (size_t)count * 2)
			return 0;
		for (uint16_t item = 0; item < count; item++) {
			uint16_t candidate;

			if (!gui_font_read_u16(table, size, offset + 4 + (size_t)item * 2,
					       &candidate))
				return 0;
			if (candidate == glyph) {
				*index = item;
				return 1;
			}
		}
		return 0;
	}
	if (format == 2) {
		if (!gui_font_read_u16(table, size, offset + 2, &count) ||
		    offset > size || size - offset < 4 + (size_t)count * 6)
			return 0;
		for (uint16_t item = 0; item < count; item++) {
			size_t range = offset + 4 + (size_t)item * 6;
			uint16_t first, last, first_index;

			if (!gui_font_read_u16(table, size, range, &first) ||
			    !gui_font_read_u16(table, size, range + 2, &last) ||
			    !gui_font_read_u16(table, size, range + 4, &first_index))
				return 0;
			if (glyph >= first && glyph <= last) {
				*index = (uint16_t)(first_index + glyph - first);
				return 1;
			}
		}
	}
	return 0;
}

static int gui_font_gsub_ligature_subtable(const uint8_t *table, size_t size,
					    size_t offset,
					    const FT_UInt *components,
					    size_t component_count,
					    FT_UInt *ligature_glyph)
{
	uint16_t format, coverage_offset, set_count, coverage_index;
	size_t set_offsets;
	size_t set_offset;
	uint16_t ligature_count;

	if (!gui_font_read_u16(table, size, offset, &format) || format != 1 ||
	    !gui_font_read_u16(table, size, offset + 2, &coverage_offset) ||
	    !gui_font_read_u16(table, size, offset + 4, &set_count) ||
	    offset > size || size - offset < 6 + (size_t)set_count * 2 ||
	    !gui_font_gsub_coverage_index(table, size, offset + coverage_offset,
					   components[0], &coverage_index) ||
	    coverage_index >= set_count)
		return 0;
	set_offsets = offset + 6;
	{
		uint16_t relative_offset;

		if (!gui_font_read_u16(table, size,
				       set_offsets + (size_t)coverage_index * 2,
				       &relative_offset))
			return 0;
		set_offset = offset + relative_offset;
	}
	if (!gui_font_read_u16(table, size, set_offset, &ligature_count) ||
	    set_offset > size || size - set_offset < 2 + (size_t)ligature_count * 2)
		return 0;
	for (uint16_t item = 0; item < ligature_count; item++) {
		uint16_t relative_offset, ligature_glyph_index, ligature_components;
		size_t ligature_offset;
		int matches = 1;

		if (!gui_font_read_u16(table, size,
				       set_offset + 2 + (size_t)item * 2,
				       &relative_offset))
			return 0;
		ligature_offset = set_offset + relative_offset;
		if (!gui_font_read_u16(table, size, ligature_offset,
				       &ligature_glyph_index) ||
		    !gui_font_read_u16(table, size, ligature_offset + 2,
				       &ligature_components) ||
		    ligature_components != component_count ||
		    ligature_offset > size ||
		    size - ligature_offset < 4 + (component_count - 1) * 2)
			continue;
		for (size_t component = 1; component < component_count; component++) {
			uint16_t candidate;

			if (!gui_font_read_u16(table, size,
					       ligature_offset + 4 + (component - 1) * 2,
					       &candidate) || candidate != components[component]) {
				matches = 0;
				break;
			}
		}
		if (matches) {
			*ligature_glyph = ligature_glyph_index;
			return 1;
		}
	}
	return 0;
}

static int gui_font_gsub_lookup_ligature(const uint8_t *table, size_t size,
					 size_t lookup,
					 const FT_UInt *components,
					 size_t component_count,
					 FT_UInt *ligature_glyph)
{
	uint16_t lookup_type, subtable_count;

	if (lookup > size || size - lookup < 6 ||
	    !gui_font_read_u16(table, size, lookup, &lookup_type) ||
	    !gui_font_read_u16(table, size, lookup + 4, &subtable_count) ||
	    size - lookup < 6 + (size_t)subtable_count * 2)
		return 0;
	for (uint16_t subtable_index = 0; subtable_index < subtable_count;
	     subtable_index++) {
		uint16_t subtable_offset;
		size_t subtable;
		uint16_t subtable_type = lookup_type;

		if (!gui_font_read_u16(table, size,
				       lookup + 6 + (size_t)subtable_index * 2,
				       &subtable_offset))
			continue;
		subtable = lookup + subtable_offset;
		if (lookup_type == 7) {
			uint16_t extension_format;
			uint32_t extension_offset;

			if (!gui_font_read_u16(table, size, subtable,
					       &extension_format) || extension_format != 1 ||
			    !gui_font_read_u16(table, size, subtable + 2,
					       &subtable_type) ||
			    !gui_font_read_u32(table, size, subtable + 4,
					       &extension_offset))
				continue;
			if (subtable > size || extension_offset > size - subtable)
				continue;
			subtable += extension_offset;
		}
		if (subtable_type == 4 &&
		    gui_font_gsub_ligature_subtable(table, size, subtable,
						   components, component_count,
						   ligature_glyph))
			return 1;
	}
	return 0;
}

static int gui_font_gsub_ligature(const uint8_t *table, size_t size,
				  const FT_UInt *components,
				  size_t component_count, uint32_t feature_tag,
				  FT_UInt *ligature_glyph)
{
	uint16_t lookup_list_offset, lookup_count;
	size_t lookup_list;

	if (size < 10 || !gui_font_read_u16(table, size, 8, &lookup_list_offset))
		return 0;
	lookup_list = lookup_list_offset;
	if (!gui_font_read_u16(table, size, lookup_list, &lookup_count) ||
	    lookup_list > size || size - lookup_list < 2 + (size_t)lookup_count * 2)
		return 0;
	if (feature_tag == 0) {
		for (uint16_t lookup_index = 0; lookup_index < lookup_count;
		     lookup_index++) {
			uint16_t lookup_offset;

			if (!gui_font_read_u16(table, size,
					       lookup_list + 2 + (size_t)lookup_index * 2,
					       &lookup_offset))
				continue;
			if (gui_font_gsub_lookup_ligature(table, size,
					lookup_list + lookup_offset, components,
					component_count, ligature_glyph))
				return 1;
		}
		return 0;
	}
	/* Standard text ligatures are selected through the `liga` feature list. */
	{
		uint16_t feature_list_offset, feature_count;
		size_t feature_list;

		if (!gui_font_read_u16(table, size, 6, &feature_list_offset))
			return 0;
		feature_list = feature_list_offset;
		if (!gui_font_read_u16(table, size, feature_list, &feature_count) ||
		    feature_list > size ||
		    size - feature_list < 2 + (size_t)feature_count * 6)
			return 0;
		for (uint16_t feature_index = 0; feature_index < feature_count;
		     feature_index++) {
			size_t record = feature_list + 2 + (size_t)feature_index * 6;
			uint32_t tag;
			uint16_t feature_offset, feature_lookup_count;
			size_t feature;

			if (!gui_font_read_u32(table, size, record, &tag) ||
			    tag != feature_tag ||
			    !gui_font_read_u16(table, size, record + 4, &feature_offset))
				continue;
			feature = feature_list + feature_offset;
			if (!gui_font_read_u16(table, size, feature + 2,
					       &feature_lookup_count) ||
			    feature > size ||
			    size - feature < 4 + (size_t)feature_lookup_count * 2)
				continue;
			for (uint16_t item = 0; item < feature_lookup_count; item++) {
				uint16_t lookup_index, lookup_offset;

				if (!gui_font_read_u16(table, size,
						       feature + 4 + (size_t)item * 2,
						       &lookup_index) || lookup_index >= lookup_count ||
				    !gui_font_read_u16(table, size,
						       lookup_list + 2 + (size_t)lookup_index * 2,
						       &lookup_offset))
					continue;
				if (gui_font_gsub_lookup_ligature(table, size,
						lookup_list + lookup_offset, components,
						component_count, ligature_glyph))
					return 1;
			}
		}
	}
	return 0;
}

static uint64_t gui_font_sequence_hash(const uint32_t *codepoints, size_t count)
{
	uint64_t hash = UINT64_C(1469598103934665603);

	for (size_t index = 0; index < count; index++) {
		hash ^= codepoints[index];
		hash *= UINT64_C(1099511628211);
	}
	return hash ^ count;
}

static gui_font_cache_entry *gui_font_find_sequence_entry(gui_font *font,
							   uint64_t hash,
							   int is_ligature)
{
	for (int index = 0; index < GUI_FONT_CACHE_MAX; index++)
		if (font->cache[index].valid &&
		    (is_ligature ? font->cache[index].is_ligature :
		     font->cache[index].is_sequence) &&
		    font->cache[index].sequence_hash == hash &&
		    font->cache[index].color_emoji == font->color_emoji)
			return &font->cache[index];
	return NULL;
}

static int gui_font_load_gsub(FT_Face face, uint8_t **table, size_t *table_size)
{
	FT_ULong size = 0;
	uint8_t *data;

	if (FT_Load_Sfnt_Table(face, FT_MAKE_TAG('G', 'S', 'U', 'B'), 0, NULL,
				&size) || size < 10 || size > 2 * 1024 * 1024)
		return 0;
	data = malloc((size_t)size);
	if (data == NULL)
		return 0;
	if (FT_Load_Sfnt_Table(face, FT_MAKE_TAG('G', 'S', 'U', 'B'), 0, data,
				&size)) {
		free(data);
		return 0;
	}
	*table = data;
	*table_size = (size_t)size;
	return 1;
}

static int gui_font_get_gsub(gui_font *font)
{
	if (!font->gsub_load_attempted) {
		font->gsub_load_attempted = 1;
		gui_font_load_gsub(font->face, &font->gsub_data, &font->gsub_size);
	}
	return font->gsub_data != NULL;
}

static int gui_font_find_emoji_ligature(FT_Face face,
					const uint32_t *codepoints, size_t count,
					FT_UInt *ligature_glyph)
{
	uint8_t *table = NULL;
	size_t table_size = 0;
	FT_UInt components[GUI_FONT_SEQUENCE_MAX];
	size_t component_count = 0;
	int has_joiner = 0;
	int found = 0;

	for (size_t index = 0; index < count; index++) {
		if (codepoints[index] == 0x200d)
			has_joiner = 1;
		if (gui_font_is_variation_selector(codepoints[index]))
			continue;
		if (component_count == GUI_FONT_SEQUENCE_MAX)
			return 0;
		components[component_count] = FT_Get_Char_Index(face, codepoints[index]);
		if (components[component_count++] == 0)
			return 0;
	}
	if (!has_joiner || component_count < 2 ||
	    !gui_font_load_gsub(face, &table, &table_size))
		return 0;
	found = gui_font_gsub_ligature(table, table_size, components,
				       component_count, 0, ligature_glyph);
	free(table);
	return found;
}

static int gui_font_is_emoji_face(const gui_font *font)
{
	return font->face->family_name != NULL &&
		strstr(font->face->family_name, "Emoji") != NULL;
}

static int gui_font_rasterize_emoji_fallback(gui_font *font,
						      const char *path,
						      int require_color,
						      uint32_t codepoint,
						      uint32_t variation_selector,
						      gui_font_cache_entry *entry)
{
	for (int index = 0; index < font->fallback_count; index++) {
		gui_font_fallback *fallback = &font->fallbacks[index];
		FT_Face fallback_face;
		gui_font_cache_entry candidate = { 0 };

		if (strcmp(fallback->path, path))
			continue;
		fallback_face = gui_font_fallback_face(font, fallback);
		if (fallback_face != NULL &&
		    gui_font_rasterize(fallback_face, codepoint, variation_selector,
				       font->bold, fallback->scale_x_numerator,
				       fallback->scale_x_denominator,
				       fallback->scale_y_numerator,
				       fallback->scale_y_denominator, &candidate) &&
		    (candidate.color != NULL) == require_color) {
			*entry = candidate;
			return 1;
		}
		free(candidate.alpha);
		free(candidate.color);
	}
	return 0;
}

int gui_font_get_glyph_variant(gui_font *font, uint32_t codepoint,
			       uint32_t variation_selector,
			       gui_font_glyph *glyph)
{
	gui_font_cache_entry *entry;

	if (font == NULL || glyph == NULL || codepoint > 0x10ffff ||
	    (variation_selector != 0 &&
	     !gui_font_is_variation_selector(variation_selector)))
		return 0;
	if (codepoint == 0x200d ||
	    (variation_selector == 0 && gui_font_is_variation_selector(codepoint))) {
		memset(glyph, 0, sizeof(*glyph));
		return 1;
	}
	entry = gui_font_find_entry(font, codepoint, variation_selector);
	if (entry == NULL) {
		int new_entry = font->cache_count < GUI_FONT_CACHE_MAX;
		int rasterized = 0;

		entry = gui_font_new_entry(font);
		if (!gui_font_is_emoji_face(font) &&
		    (variation_selector == 0xfe0f ||
		     (variation_selector == 0 &&
		      gui_text_codepoint_is_emoji_presentation(codepoint)))) {
			int use_color = variation_selector == 0xfe0f || font->color_emoji;

			rasterized = gui_font_rasterize_emoji_fallback(font,
				use_color ? GUI_FONT_COLOR_EMOJI_PATH : GUI_FONT_MONO_EMOJI_PATH,
				use_color, codepoint, variation_selector, entry);
		}
		if (variation_selector != 0) {
			if (!rasterized)
				rasterized = gui_font_rasterize(font->face, codepoint,
				variation_selector, font->bold, 1, 1, 1, 1, entry);
			for (int index = 0; !rasterized && index < font->fallback_count; index++) {
				FT_Face fallback_face = gui_font_fallback_face(font,
									 &font->fallbacks[index]);

				if (fallback_face != NULL)
					rasterized = gui_font_rasterize(fallback_face,
						codepoint, variation_selector, font->bold,
						font->fallbacks[index].scale_x_numerator,
						font->fallbacks[index].scale_x_denominator,
						font->fallbacks[index].scale_y_numerator,
						font->fallbacks[index].scale_y_denominator,
						entry);
			}
		}
		if (!rasterized) {
			rasterized = gui_font_rasterize(font->face, codepoint, 0,
				font->bold, 1, 1, 1, 1, entry);
			for (int index = 0; !rasterized && index < font->fallback_count; index++) {
				FT_Face fallback_face = gui_font_fallback_face(font,
								 &font->fallbacks[index]);

				if (fallback_face != NULL)
					rasterized = gui_font_rasterize(fallback_face, codepoint, 0,
								font->bold,
								font->fallbacks[index].scale_x_numerator,
								font->fallbacks[index].scale_x_denominator,
								font->fallbacks[index].scale_y_numerator,
								font->fallbacks[index].scale_y_denominator,
								entry);
			}
		}
		if (!rasterized)
			return 0;
		entry->variation_selector = variation_selector;
		entry->color_emoji = font->color_emoji;
		if (new_entry)
			font->cache_count++;
	}
	entry->used = ++font->clock;
	gui_font_copy_glyph(entry, glyph);
	return 1;
}

int gui_font_get_emoji_sequence(gui_font *font, const uint32_t *codepoints,
				size_t codepoint_count, gui_font_glyph *glyph)
{
	static const char *const emoji_paths[] = {
		GUI_FONT_COLOR_EMOJI_PATH,
		GUI_FONT_MONO_EMOJI_PATH,
	};
	gui_font_cache_entry *entry;
	uint64_t hash;
	int has_joiner = 0;
	int requests_color = 0;

	if (font == NULL || codepoints == NULL || glyph == NULL ||
	    codepoint_count < 3 || codepoint_count > GUI_FONT_SEQUENCE_MAX)
		return 0;
	for (size_t index = 0; index < codepoint_count; index++) {
		if (codepoints[index] > 0x10ffff)
			return 0;
		has_joiner |= codepoints[index] == 0x200d;
		requests_color |= codepoints[index] == 0xfe0f;
	}
	if (!has_joiner)
		return 0;
	hash = gui_font_sequence_hash(codepoints, codepoint_count);
	entry = gui_font_find_sequence_entry(font, hash, 0);
	if (entry == NULL) {
		gui_font_cache_entry rendered = { 0 };
		FT_UInt ligature_glyph;
		int preferred_color = requests_color || font->color_emoji;
		int rasterized = 0;

		if (gui_font_is_emoji_face(font) &&
		    gui_font_find_emoji_ligature(font->face, codepoints,
						 codepoint_count, &ligature_glyph) &&
		    gui_font_rasterize_glyph_index(font->face, ligature_glyph,
						   font->bold, 1, 1, 1, 1,
						   &rendered) &&
		    (!requests_color || rendered.color != NULL))
			rasterized = 1;
		else {
			free(rendered.alpha);
			free(rendered.color);
			memset(&rendered, 0, sizeof(rendered));
		}
		for (size_t path_index = 0;
		     !rasterized && path_index < sizeof(emoji_paths) / sizeof(emoji_paths[0]);
		     path_index++) {
			size_t selected_path = preferred_color ? path_index :
				1 - path_index;

			for (int fallback_index = 0;
			     !rasterized && fallback_index < font->fallback_count;
			     fallback_index++) {
				gui_font_fallback *fallback = &font->fallbacks[fallback_index];
				FT_Face fallback_face;

				if (strcmp(fallback->path, emoji_paths[selected_path]))
					continue;
				fallback_face = gui_font_fallback_face(font, fallback);
				if (fallback_face == NULL ||
				    !gui_font_find_emoji_ligature(fallback_face, codepoints,
							 codepoint_count,
							 &ligature_glyph))
					continue;
				if (gui_font_rasterize_glyph_index(fallback_face, ligature_glyph,
							   font->bold,
							   fallback->scale_x_numerator,
							   fallback->scale_x_denominator,
							   fallback->scale_y_numerator,
							   fallback->scale_y_denominator,
							   &rendered) &&
				    (!requests_color || rendered.color != NULL))
					rasterized = 1;
				else {
					free(rendered.alpha);
					free(rendered.color);
					memset(&rendered, 0, sizeof(rendered));
				}
			}
		}
		if (!rasterized)
			return 0;
		entry = gui_font_new_entry(font);
		*entry = rendered;
		entry->codepoint = codepoints[0];
		entry->sequence_hash = hash;
		entry->is_sequence = 1;
		entry->color_emoji = font->color_emoji;
		if (font->cache_count < GUI_FONT_CACHE_MAX)
			font->cache_count++;
	}
	entry->used = ++font->clock;
	gui_font_copy_glyph(entry, glyph);
	return 1;
}

int gui_font_get_ligature(gui_font *font, const uint32_t *codepoints,
			  size_t codepoint_count, gui_font_glyph *glyph)
{
	gui_font_cache_entry *entry;
	uint32_t components[GUI_FONT_SEQUENCE_MAX];
	uint64_t hash;

	if (font == NULL || !font->ligatures || codepoints == NULL || glyph == NULL ||
	    codepoint_count < 2 || codepoint_count > GUI_FONT_SEQUENCE_MAX)
		return 0;
	for (size_t index = 0; index < codepoint_count; index++) {
		if (codepoints[index] > 0x10ffff || codepoints[index] == 0x200d ||
		    gui_font_is_variation_selector(codepoints[index]))
			return 0;
		components[index] = FT_Get_Char_Index(font->face, codepoints[index]);
		if (components[index] == 0)
			return 0;
	}
	hash = gui_font_sequence_hash(codepoints, codepoint_count);
	entry = gui_font_find_sequence_entry(font, hash, 1);
	if (entry == NULL) {
		gui_font_cache_entry rendered = { 0 };
		FT_UInt ligature_glyph;

		if (!gui_font_get_gsub(font) ||
		    !gui_font_gsub_ligature(font->gsub_data, font->gsub_size,
					components, codepoint_count,
					FT_MAKE_TAG('l', 'i', 'g', 'a'), &ligature_glyph) ||
		    !gui_font_rasterize_glyph_index(font->face, ligature_glyph,
						   font->bold, 1, 1, 1, 1,
						   &rendered)) {
			free(rendered.alpha);
			free(rendered.color);
			return 0;
		}
		entry = gui_font_new_entry(font);
		*entry = rendered;
		entry->codepoint = codepoints[0];
		entry->sequence_hash = hash;
		entry->is_ligature = 1;
		entry->color_emoji = font->color_emoji;
		if (font->cache_count < GUI_FONT_CACHE_MAX)
			font->cache_count++;
	}
	entry->used = ++font->clock;
	gui_font_copy_glyph(entry, glyph);
	return 1;
}

int gui_font_get_glyph(gui_font *font, uint32_t codepoint,
		       gui_font_glyph *glyph)
{
	return gui_font_get_glyph_variant(font, codepoint, 0, glyph);
}

int gui_font_lookup(void *context, uint32_t codepoint,
		    gui_glyph_metrics *metrics)
{
	gui_font_glyph glyph;

	if (metrics == NULL || !gui_font_get_glyph(context, codepoint, &glyph))
		return 0;
	metrics->advance = glyph.advance;
	return 1;
}

int gui_font_cache_count(const gui_font *font)
{
	return font == NULL ? 0 : font->cache_count;
}

void gui_font_draw_glyph(gui_surface *surface, int x, int baseline,
			 const gui_font_glyph *glyph, gui_color color)
{
	int64_t left;
	int64_t top;
	int alpha = color >> 24;

	if (surface == NULL || surface->pixels == NULL || glyph == NULL ||
	    (glyph->alpha == NULL && glyph->color == NULL) ||
	    glyph->stride < glyph->width)
		return;
	if (alpha == 0)
		alpha = 255;
	left = (int64_t)x + glyph->x_offset;
	top = (int64_t)baseline - glyph->y_offset;
	for (int row = 0; row < glyph->height; row++)
		for (int column = 0; column < glyph->width; column++) {
			int64_t destination_x = left + column;
			int64_t destination_y = top + row;
			int coverage;
			int combined_alpha;
			int red;
			int green;
			int blue;
			gui_color destination;
			int inverse_alpha;

			if (destination_x < 0 || destination_x >= surface->width ||
			    destination_y < 0 || destination_y >= surface->height)
				continue;
			if (glyph->color != NULL) {
				gui_color source = glyph->color[row * glyph->stride + column];

				coverage = source >> 24;
				combined_alpha = coverage * alpha / 255;
				red = ((source >> 16) & 0xff) * alpha / 255;
				green = ((source >> 8) & 0xff) * alpha / 255;
				blue = (source & 0xff) * alpha / 255;
			} else {
				coverage = glyph->alpha[row * glyph->stride + column];
				combined_alpha = coverage * alpha / 255;
				red = ((color >> 16) & 0xff) * combined_alpha / 255;
				green = ((color >> 8) & 0xff) * combined_alpha / 255;
				blue = (color & 0xff) * combined_alpha / 255;
			}
			destination = surface->pixels[destination_y * surface->stride +
				destination_x];
			inverse_alpha = 255 - combined_alpha;
			surface->pixels[destination_y * surface->stride + destination_x] =
				((gui_color)(combined_alpha +
				 ((destination >> 24) & 0xff) * inverse_alpha / 255) << 24) |
				((gui_color)(red + ((destination >> 16) & 0xff) *
				 inverse_alpha / 255) << 16) |
				((gui_color)(green + ((destination >> 8) & 0xff) *
				 inverse_alpha / 255) << 8) |
				(gui_color)(blue + (destination & 0xff) * inverse_alpha / 255);
		}
}

static void gui_font_draw_cp437_fallback(gui_surface *surface, int x,
					 int baseline, gui_color color)
{
	uint8_t alpha[8 * 16];
	gui_font_glyph glyph = {
		.width = 8,
		.height = 16,
		.stride = 8,
		.alpha = alpha,
		.advance = GUI_CP437_FALLBACK_ADVANCE,
		.y_offset = 14,
	};

	for (int row = 0; row < glyph.height; row++)
		for (int column = 0; column < glyph.width; column++)
			alpha[row * glyph.stride + column] =
				gui_cp437_fallback_rows[row] & (0x80 >> column) ? 255 : 0;
	gui_font_draw_glyph(surface, x, baseline, &glyph, color);
}

void gui_font_draw_text(gui_surface *surface, int x, int baseline,
			gui_font *font, const char *text, gui_color color)
{
	const char *cursor = text;
	gui_text_glyph decoded;

	if (surface == NULL || font == NULL || text == NULL)
		return;
	while (gui_text_next(&cursor, &decoded)) {
		gui_font_glyph glyph;
		uint32_t sequence[GUI_FONT_SEQUENCE_MAX];
		size_t sequence_count = 1;
		uint32_t variation_selector = 0;
		const char *after_base = cursor;
		const char *scan = cursor;
		const char *sequence_end = cursor;
		gui_text_glyph following;
		int has_joiner = 0;

		if (gui_text_next(&scan, &following) &&
		    following.source == GUI_TEXT_GLYPH_FONT &&
		    gui_font_is_variation_selector(following.codepoint)) {
			variation_selector = following.codepoint;
			sequence[sequence_count++] = following.codepoint;
			after_base = scan;
		}
		if (decoded.codepoint == 0x200d ||
		    gui_font_is_variation_selector(decoded.codepoint))
			continue;
		sequence[0] = decoded.codepoint;
		scan = after_base;
		sequence_end = after_base;
		while (sequence_count + 2 <= GUI_FONT_SEQUENCE_MAX &&
		       gui_text_next(&scan, &following) &&
		       following.source == GUI_TEXT_GLYPH_FONT &&
		       following.codepoint == 0x200d) {
			const char *component_end = scan;
			gui_text_glyph component;

			if (!gui_text_next(&component_end, &component) ||
			    component.source != GUI_TEXT_GLYPH_FONT)
				break;
			sequence[sequence_count++] = 0x200d;
			sequence[sequence_count++] = component.codepoint;
			scan = component_end;
			while (sequence_count < GUI_FONT_SEQUENCE_MAX) {
				const char *selector_end = scan;
				gui_text_glyph selector;

				if (!gui_text_next(&selector_end, &selector) ||
				    selector.source != GUI_TEXT_GLYPH_FONT ||
				    !gui_font_is_variation_selector(selector.codepoint))
					break;
				sequence[sequence_count++] = selector.codepoint;
				scan = selector_end;
			}
			has_joiner = 1;
			sequence_end = scan;
		}
		if (has_joiner &&
		    gui_font_get_emoji_sequence(font, sequence, sequence_count, &glyph)) {
			gui_font_draw_glyph(surface, x, baseline, &glyph, color);
			x += glyph.advance;
			cursor = sequence_end;
			continue;
		}
		cursor = after_base;

		if (decoded.source == GUI_TEXT_GLYPH_FONT &&
		    gui_font_get_glyph_variant(font, decoded.codepoint,
					       variation_selector, &glyph)) {
			gui_font_draw_glyph(surface, x, baseline, &glyph, color);
			x += glyph.advance;
		} else {
			/* Keep malformed and missing text visible without a font glyph. */
			gui_font_draw_cp437_fallback(surface, x, baseline, color);
			x += GUI_CP437_FALLBACK_ADVANCE;
		}
	}
}
