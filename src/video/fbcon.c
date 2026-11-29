#include <fs/tty/console.h>
#include <fs/fbdev.h>
#include <errno.h>
#include <lib/string.h>
#include <lib/spinlock.h>
#include <sched.h>
#include <wait.h>
#include <video/fb.h>
#include <video/fbcon.h>

#define FONT_WIDTH 9
#define FONT_HEIGHT 16
#define FONT_GLYPH_WIDTH 18
#define FONT_GLYPH_HEIGHT 32
#define LINE_GAP 2
#define CELL_HEIGHT (FONT_HEIGHT + LINE_GAP)
#define TERMINAL_PADDING_X FONT_WIDTH
#define TERMINAL_PADDING_Y CELL_HEIGHT
#define CONTENT_WIDTH (N_COL * FONT_WIDTH)
#define CONTENT_HEIGHT (N_ROW * CELL_HEIGHT)
#define CANVAS_WIDTH (CONTENT_WIDTH + 2 * TERMINAL_PADDING_X)
#define CANVAS_HEIGHT (CONTENT_HEIGHT + 2 * TERMINAL_PADDING_Y)

#ifdef CONFIG_FBCON_START_FAILURE_SELF_TEST
#define FBCON_PRESENTER_UNUSED __attribute__((unused))
#else
#define FBCON_PRESENTER_UNUSED
#endif

static const uint8_t font_cp437[256][FONT_GLYPH_HEIGHT][FONT_GLYPH_WIDTH] = {
#include "font_cp437_18x32_gray.inc"
};

static const uint8_t font_unicode[720][FONT_GLYPH_HEIGHT][FONT_GLYPH_WIDTH] = {
#include "font_unicode_18x32_gray.inc"
};

static int unicode_glyph_index(uint32_t codepoint)
{
	if (codepoint >= 0x2500 && codepoint < 0x2580)
		return 96 + codepoint - 0x2500;
	if (codepoint >= 0x2580 && codepoint < 0x25a0)
		return 224 + codepoint - 0x2580;
	if (codepoint >= 0x2800 && codepoint < 0x2900)
		return 256 + codepoint - 0x2800;
	if (codepoint >= 0x2190 && codepoint < 0x2200)
		return 512 + codepoint - 0x2190;
	if (codepoint >= 0x25a0 && codepoint < 0x2600)
		return 624 + codepoint - 0x25a0;
	return -1;
}

static const uint8_t (*fbcon_glyph(uint32_t codepoint))[FONT_GLYPH_WIDTH]
{
	int index;

	if (codepoint >= 0x20 && codepoint <= 0x7f)
		return font_cp437[codepoint];
	if (codepoint >= 0xa0 && codepoint < 0x100)
		return font_unicode[codepoint - 0xa0];
	index = unicode_glyph_index(codepoint);
	if (index >= 0)
		return font_unicode[index];
	return font_cp437['?'];
}

static const uint8_t palette[16][3] = {
	{ 0, 0, 0 }, { 0, 0, 170 }, { 0, 170, 0 }, { 0, 170, 170 },
	{ 170, 0, 0 }, { 170, 0, 170 }, { 170, 85, 0 }, { 170, 170, 170 },
	{ 85, 85, 85 }, { 85, 85, 255 }, { 85, 255, 85 }, { 85, 255, 255 },
	{ 255, 85, 85 }, { 255, 85, 255 }, { 255, 255, 85 }, { 255, 255, 255 },
};

static wait_queue_t fbcon_wait;
static spinlock_t fbcon_lock = SPINLOCK_UNLOCKED;
static int fbcon_pending;
static volatile int fbcon_started;
static int fbcon_full_repaint;
static int fbcon_graphics_console;

struct fbcon_layout {
	unsigned int left;
	unsigned int top;
	unsigned int width;
	unsigned int height;
};

struct fbcon_snapshot {
	uint16_t mem[N_ROW][N_COL];
	uint32_t glyph[N_ROW][N_COL];
	uint16_t last_mem[N_ROW][N_COL];
	uint32_t last_glyph[N_ROW][N_COL];
	unsigned int pos_y, pos_x;
	unsigned int last_pos_y, last_pos_x;
	int cursor_hidden;
	int last_cursor_hidden;
	int initialized;
};

static struct fbcon_snapshot snapshot;

int fbcon_enabled(void)
{
	return fb_is_enabled();
}

static uint32_t scale_component(uint8_t value, uint32_t bits)
{
	uint32_t maximum;
	if (!bits)
		return 0;
	maximum = (1U << bits) - 1;
	return (value * maximum + 127) / 255;
}

static void fbcon_pixel(unsigned int x, unsigned int y, const uint8_t rgb[3])
{
	const struct fb_info *fb = fb_get_info();
	uint32_t pixel;
	uint8_t *dst;

	if (x >= fb->width || y >= fb->height)
		return;
	pixel = (scale_component(rgb[0], fb->red.length) << fb->red.offset) |
		(scale_component(rgb[1], fb->green.length) << fb->green.offset) |
		(scale_component(rgb[2], fb->blue.length) << fb->blue.offset);
	dst = (uint8_t *)fb->virt_addr + y * fb->pitch + x * ((fb->bpp + 7) / 8);
	switch (fb->bpp) {
	case 15:
	case 16:
		*(uint16_t *)dst = pixel;
		break;
	case 24:
		dst[0] = pixel;
		dst[1] = pixel >> 8;
		dst[2] = pixel >> 16;
		break;
	default:
		*(uint32_t *)dst = pixel;
		break;
	}
}

static void fbcon_layout(struct fbcon_layout *layout)
{
	const struct fb_info *fb = fb_get_info();
	unsigned int canvas_left, canvas_top, canvas_width, canvas_height;
	unsigned int content_right, content_bottom;

	if ((uint64_t)fb->width * CANVAS_HEIGHT <=
	    (uint64_t)fb->height * CANVAS_WIDTH) {
		canvas_width = fb->width;
		canvas_height = (uint64_t)fb->width * CANVAS_HEIGHT / CANVAS_WIDTH;
	} else {
		canvas_height = fb->height;
		canvas_width = (uint64_t)fb->height * CANVAS_WIDTH / CANVAS_HEIGHT;
	}
	canvas_left = (fb->width - canvas_width) / 2;
	canvas_top = (fb->height - canvas_height) / 2;
	layout->left = canvas_left +
		(uint64_t)canvas_width * TERMINAL_PADDING_X / CANVAS_WIDTH;
	layout->top = canvas_top +
		(uint64_t)canvas_height * TERMINAL_PADDING_Y / CANVAS_HEIGHT;
	content_right = canvas_left + (uint64_t)canvas_width *
		(TERMINAL_PADDING_X + CONTENT_WIDTH) / CANVAS_WIDTH;
	content_bottom = canvas_top + (uint64_t)canvas_height *
		(TERMINAL_PADDING_Y + CONTENT_HEIGHT) / CANVAS_HEIGHT;
	layout->width = content_right - layout->left;
	layout->height = content_bottom - layout->top;
}

static unsigned int fbcon_glyph_value(
	const uint8_t (*glyph)[FONT_GLYPH_WIDTH], unsigned int x, unsigned int y)
{
	return glyph[y][x];
}

static unsigned int fbcon_sample_glyph(
	const uint8_t (*glyph)[FONT_GLYPH_WIDTH], unsigned int x, unsigned int y,
	unsigned int width, unsigned int height)
{
	int source_x = ((2 * x + 1) * FONT_GLYPH_WIDTH * 256) / (2 * width) - 128;
	int source_y = ((2 * y + 1) * FONT_GLYPH_HEIGHT * 256) / (2 * height) - 128;
	unsigned int x0, x1, y0, y1, x_fraction, y_fraction;
	unsigned int tl, tr, bl, br;

	if (source_x <= 0) {
		x0 = x1 = 0;
		x_fraction = 0;
	} else if (source_x >= (FONT_GLYPH_WIDTH - 1) * 256) {
		x0 = x1 = FONT_GLYPH_WIDTH - 1;
		x_fraction = 0;
	} else {
		x0 = source_x / 256;
		x1 = x0 + 1;
		x_fraction = source_x % 256;
	}
	if (source_y <= 0) {
		y0 = y1 = 0;
		y_fraction = 0;
	} else if (source_y >= (FONT_GLYPH_HEIGHT - 1) * 256) {
		y0 = y1 = FONT_GLYPH_HEIGHT - 1;
		y_fraction = 0;
	} else {
		y0 = source_y / 256;
		y1 = y0 + 1;
		y_fraction = source_y % 256;
	}
	tl = fbcon_glyph_value(glyph, x0, y0);
	tr = fbcon_glyph_value(glyph, x1, y0);
	bl = fbcon_glyph_value(glyph, x0, y1);
	br = fbcon_glyph_value(glyph, x1, y1);
	return (tl * (256 - x_fraction) * (256 - y_fraction) +
		tr * x_fraction * (256 - y_fraction) +
		bl * (256 - x_fraction) * y_fraction +
		br * x_fraction * y_fraction + 32768) >> 16;
}

static void fbcon_blend(uint8_t rgb[3], const uint8_t *fg, const uint8_t *bg,
			 unsigned int coverage)
{
	unsigned int channel;

	for (channel = 0; channel < 3; channel++)
		rgb[channel] = (fg[channel] * coverage +
				bg[channel] * (255 - coverage) + 127) / 255;
}

static void fbcon_glyph_bounds(unsigned int top, unsigned int bottom,
			       unsigned int *glyph_top, unsigned int *glyph_bottom)
{
	unsigned int cell_height = bottom - top;
	unsigned int glyph_height =
		(cell_height * FONT_HEIGHT + CELL_HEIGHT / 2) / CELL_HEIGHT;

	if (!glyph_height)
		glyph_height = 1;
	if (glyph_height > cell_height)
		glyph_height = cell_height;
	*glyph_top = top + (cell_height - glyph_height) / 2;
	*glyph_bottom = *glyph_top + glyph_height;
}

static void fbcon_cell(const struct fbcon_layout *layout, unsigned int row,
			unsigned int col, uint16_t cell, uint32_t codepoint)
{
	const uint8_t *fg = palette[(cell >> 8) & 0x0f];
	const uint8_t *bg = palette[(cell >> 12) & 0x0f];
	const uint8_t (*glyph)[FONT_GLYPH_WIDTH] = fbcon_glyph(codepoint);
	unsigned int left = layout->left + col * layout->width / N_COL;
	unsigned int right = layout->left + (col + 1) * layout->width / N_COL;
	unsigned int top = layout->top + row * layout->height / N_ROW;
	unsigned int bottom = layout->top + (row + 1) * layout->height / N_ROW;
	unsigned int glyph_top, glyph_bottom;
	unsigned int x, y;

	fbcon_glyph_bounds(top, bottom, &glyph_top, &glyph_bottom);
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			uint8_t rgb[3];
			unsigned int coverage = 0;

			if (y >= glyph_top && y < glyph_bottom)
				coverage = fbcon_sample_glyph(glyph, x - left,
					y - glyph_top, right - left,
					glyph_bottom - glyph_top);

			fbcon_blend(rgb, fg, bg, coverage);
			fbcon_pixel(x, y, rgb);
		}
	}
}

static void fbcon_cursor(const struct fbcon_layout *layout, unsigned int row,
			 unsigned int col, uint16_t cell)
{
	const uint8_t *color = palette[(cell >> 8) & 0x0f];
	unsigned int left = layout->left + col * layout->width / N_COL;
	unsigned int right = layout->left + (col + 1) * layout->width / N_COL;
	unsigned int top = layout->top + row * layout->height / N_ROW;
	unsigned int bottom = layout->top + (row + 1) * layout->height / N_ROW;
	unsigned int glyph_top, glyph_bottom;
	unsigned int underline_height;
	unsigned int underline_top;
	unsigned int x, y;

	fbcon_glyph_bounds(top, bottom, &glyph_top, &glyph_bottom);
	underline_height = ((glyph_bottom - glyph_top) * 2 + FONT_HEIGHT - 1) /
		FONT_HEIGHT;
	underline_top = glyph_bottom - underline_height;
	for (y = underline_top; y < glyph_bottom; y++)
		for (x = left; x < right; x++)
			fbcon_pixel(x, y, color);
}

static void fbcon_paint(int full)
{
	const struct fb_info *fb = fb_get_info();
	struct fbcon_layout layout;
	unsigned int x, y;

	if (fb->width < CANVAS_WIDTH || fb->height < N_ROW * FONT_HEIGHT)
		return;
	console_snapshot_foreground(snapshot.mem, snapshot.glyph,
				    &snapshot.pos_y, &snapshot.pos_x,
				    &snapshot.cursor_hidden);
	fbcon_layout(&layout);
	if (full || !snapshot.initialized)
		memset(fb->virt_addr, 0, fb->size);

	if (!full && !snapshot.last_cursor_hidden && snapshot.initialized &&
	    (snapshot.last_pos_x != snapshot.pos_x ||
	     snapshot.last_pos_y != snapshot.pos_y ||
	     snapshot.last_cursor_hidden != snapshot.cursor_hidden))
		fbcon_cell(&layout, snapshot.last_pos_y, snapshot.last_pos_x,
			   snapshot.mem[snapshot.last_pos_y][snapshot.last_pos_x],
			   snapshot.glyph[snapshot.last_pos_y][snapshot.last_pos_x]);

	for (y = 0; y < N_ROW; y++)
		for (x = 0; x < N_COL; x++)
			if (full || !snapshot.initialized ||
			    snapshot.mem[y][x] != snapshot.last_mem[y][x] ||
			    snapshot.glyph[y][x] != snapshot.last_glyph[y][x])
				fbcon_cell(&layout, y, x, snapshot.mem[y][x],
					   snapshot.glyph[y][x]);

	if (!snapshot.cursor_hidden)
		fbcon_cursor(&layout, snapshot.pos_y, snapshot.pos_x,
			     snapshot.mem[snapshot.pos_y][snapshot.pos_x]);

	memcpy(snapshot.last_mem, snapshot.mem, sizeof(snapshot.mem));
	memcpy(snapshot.last_glyph, snapshot.glyph, sizeof(snapshot.glyph));
	snapshot.last_pos_x = snapshot.pos_x;
	snapshot.last_pos_y = snapshot.pos_y;
	snapshot.last_cursor_hidden = snapshot.cursor_hidden;
	snapshot.initialized = 1;
}

static void fbcon_clear_graphics(void)
{
	const struct fb_info *fb = fb_get_info();

	memset(fb->virt_addr, 0, fb->size);
}

static void FBCON_PRESENTER_UNUSED fbcon_thread(void *arg)
{
	(void)arg;
	memcpy(current->comm, "[fbcon]", sizeof("[fbcon]"));
	for (;;) {
		int full;
		int graphics;

		irq_save();
		ACQUIRE_LOCK(&fbcon_lock);
		if (!fbcon_pending) {
			sleep_on(&fbcon_wait, TASK_UNINTERRUPTIBLE, &fbcon_lock);
			continue;
		}
		full = fbcon_full_repaint;
		graphics = fbcon_graphics_console;
		fbcon_pending = 0;
		fbcon_full_repaint = 0;
		RELEASE_LOCK(&fbcon_lock);
		irq_restore();
		if (graphics) {
			/* A routine TTY refresh must not erase active graphics scanout. */
			if (full)
				fbcon_clear_graphics();
		} else {
			fbcon_paint(full);
		}
		fbdev_console_state_changed(graphics);
	}
}

static void fbcon_queue(int full)
{
	unsigned long flags;

	if (!fb_is_enabled() || !fbcon_started)
		return;
	spin_lock_irqsave(&fbcon_lock, flags);
	fbcon_pending = 1;
	if (full)
		fbcon_full_repaint = 1;
	spin_unlock_irqrestore(&fbcon_lock, flags);
	wake_up_all(&fbcon_wait);
}

void fbcon_console_changed(struct console *con)
{
	(void)con;
	fbcon_queue(0);
}

void fbcon_console_switched(struct console *con)
{
	(void)con;
	unsigned long flags;

	spin_lock_irqsave(&fbcon_lock, flags);
	fbcon_graphics_console = 0;
	spin_unlock_irqrestore(&fbcon_lock, flags);
	fbdev_console_transition_started();
	fbcon_queue(1);
}

void fbcon_graphics_console_entered(void)
{
	unsigned long flags;

	if (!fb_is_enabled() || !fbcon_started)
		return;
	spin_lock_irqsave(&fbcon_lock, flags);
	fbcon_graphics_console = 1;
	spin_unlock_irqrestore(&fbcon_lock, flags);
	fbdev_console_transition_started();
	fbcon_queue(1);
}

static int fbcon_spawn_presenter(void)
{
#ifdef CONFIG_FBCON_START_FAILURE_SELF_TEST
	/* The rebuilt failure fixture reaches the same checked startup boundary. */
	return -ENOMEM;
#else
	return kernel_thread(fbcon_thread, NULL);
#endif
}

void fbcon_start(void)
{
	int result;

	if (!fb_is_enabled() || fbcon_started)
		return;
	init_wait_queue(&fbcon_wait);
	result = fbcon_spawn_presenter();
	if (result < 0)
		hang("fbcon: presenter thread start failed: %d", result);
	fbcon_started = 1;
	fbcon_queue(1);
}
