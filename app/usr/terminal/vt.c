#include "vt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gui/text.h>

#define TERMINAL_VT_REPLACEMENT 0xfffdu
#define TERMINAL_VT_STATE_TEXT 0U
#define TERMINAL_VT_STATE_ESCAPE 1U
#define TERMINAL_VT_STATE_CSI 2U
#define TERMINAL_VT_STATE_OSC 3U
#define TERMINAL_VT_STATE_OSC_ESCAPE 4U
#define TERMINAL_VT_STATE_CHARSET 5U

static void terminal_vt_blank_cells(terminal_vt_cell *cells, size_t count,
		uint32_t background)
{
	terminal_vt_cell blank = { .foreground = TERMINAL_VT_COLOR_DEFAULT,
		.background = background };

	for (size_t index = 0; index < count; index++)
		cells[index] = blank;
}

static void terminal_vt_set_cursor(terminal_vt *terminal, uint32_t row,
				   uint32_t column);

static int terminal_vt_row_soft_wrapped(const terminal_vt_cell *row,
					uint32_t columns)
{
	return (row[columns - 1].flags & TERMINAL_VT_CELL_SOFT_WRAP) != 0;
}

static void terminal_vt_set_row_soft_wrapped(terminal_vt_cell *row,
					     uint32_t columns, int soft_wrapped)
{
	if (soft_wrapped)
		row[columns - 1].flags |= TERMINAL_VT_CELL_SOFT_WRAP;
	else
		row[columns - 1].flags &= (uint8_t)~TERMINAL_VT_CELL_SOFT_WRAP;
}

static void terminal_vt_clear_wide_at(terminal_vt *terminal, uint32_t row,
				      uint32_t column)
{
	terminal_vt_cell *line = terminal->cells + (size_t)row * terminal->columns;
	terminal_vt_cell *cell = line + column;

	if (cell->flags & TERMINAL_VT_CELL_WIDE_TRAIL) {
		if (column != 0) {
			line[column - 1].codepoint = 0;
			line[column - 1].variation_selector = 0;
			line[column - 1].sequence_length = 0;
			memset(line[column - 1].sequence, 0,
			       sizeof(line[column - 1].sequence));
			line[column - 1].flags &= TERMINAL_VT_CELL_SOFT_WRAP;
		}
		cell->codepoint = 0;
		cell->variation_selector = 0;
		cell->sequence_length = 0;
		memset(cell->sequence, 0, sizeof(cell->sequence));
		cell->flags &= TERMINAL_VT_CELL_SOFT_WRAP;
	} else if (cell->codepoint != 0 &&
		   gui_text_codepoint_columns(cell->codepoint) == 2 &&
		   column + 1 < terminal->columns &&
		   (line[column + 1].flags & TERMINAL_VT_CELL_WIDE_TRAIL)) {
		line[column + 1].codepoint = 0;
		line[column + 1].variation_selector = 0;
		line[column + 1].sequence_length = 0;
		memset(line[column + 1].sequence, 0,
		       sizeof(line[column + 1].sequence));
		line[column + 1].flags &= TERMINAL_VT_CELL_SOFT_WRAP;
	}
}

static void terminal_vt_repair_wide_row(terminal_vt *terminal, uint32_t row)
{
	terminal_vt_cell *line = terminal->cells + (size_t)row * terminal->columns;

	for (uint32_t column = 0; column < terminal->columns; column++) {
		terminal_vt_cell *cell = line + column;

		if (cell->flags & TERMINAL_VT_CELL_WIDE_TRAIL) {
			if (column == 0 || line[column - 1].codepoint == 0 ||
			    gui_text_codepoint_columns(line[column - 1].codepoint) != 2) {
				cell->codepoint = 0;
				cell->variation_selector = 0;
				cell->sequence_length = 0;
				memset(cell->sequence, 0, sizeof(cell->sequence));
				cell->flags &= TERMINAL_VT_CELL_SOFT_WRAP;
			}
		} else if (terminal->columns > 1 && cell->codepoint != 0 &&
			   gui_text_codepoint_columns(cell->codepoint) == 2 &&
			   (column + 1 == terminal->columns ||
			    !(line[column + 1].flags & TERMINAL_VT_CELL_WIDE_TRAIL))) {
			cell->codepoint = 0;
			cell->variation_selector = 0;
			cell->sequence_length = 0;
			memset(cell->sequence, 0, sizeof(cell->sequence));
			cell->flags &= TERMINAL_VT_CELL_SOFT_WRAP;
		}
	}
}

static void terminal_vt_repair_wide_cells(terminal_vt *terminal)
{
	for (uint32_t row = 0; row < terminal->rows; row++)
		terminal_vt_repair_wide_row(terminal, row);
}

static void terminal_vt_scroll_region(terminal_vt *terminal)
{
	size_t row_bytes = (size_t)terminal->columns * sizeof(*terminal->cells);
	terminal_vt_cell *top = terminal->cells +
		(size_t)terminal->scroll_top * terminal->columns;
	uint32_t row_count = terminal->scroll_bottom - terminal->scroll_top;

	if (!terminal->using_alternate && terminal->scroll_top == 0 &&
	    terminal->scroll_bottom == terminal->rows - 1 &&
	    terminal->scrollback_lines != 0) {
		terminal_vt_cell *destination = terminal->scrollback_cells +
			(size_t)((terminal->scrollback_head + terminal->scrollback_count) %
			terminal->scrollback_lines) * terminal->columns;

		memcpy(destination, terminal->cells,
		       (size_t)terminal->columns * sizeof(*destination));
		if (terminal->scrollback_count < terminal->scrollback_lines)
			terminal->scrollback_count++;
		else
			terminal->scrollback_head = (terminal->scrollback_head + 1) %
				terminal->scrollback_lines;
		if (terminal->view_offset != 0 && terminal->view_offset < terminal->scrollback_count)
			terminal->view_offset++;
	}

	/* A one-row margin clears its only line instead of reading past it. */
	if (row_count != 0)
		memmove(top, top + terminal->columns, row_bytes * row_count);
	terminal_vt_blank_cells(terminal->cells + (size_t)terminal->scroll_bottom * terminal->columns,
		terminal->columns, terminal->background);
}

static void terminal_vt_line_feed(terminal_vt *terminal)
{
	if (terminal->cursor_row == terminal->scroll_bottom) {
		terminal_vt_scroll_region(terminal);
		return;
	}
	if (terminal->cursor_row + 1 < terminal->rows) {
		terminal->cursor_row++;
		return;
	}
}

static void terminal_vt_put(terminal_vt *terminal, uint32_t codepoint)
{
	uint32_t width = gui_text_codepoint_columns(codepoint);
	uint32_t row;
	uint32_t column;

	/* Variation selectors and joined emoji extend the previous cell. */
	if ((codepoint >= 0xfe00 && codepoint <= 0xfe0f) ||
	    (codepoint >= 0xe0100 && codepoint <= 0xe01ef)) {
		if (terminal->last_printed_valid) {
			terminal_vt_cell *cell = terminal->cells +
				(size_t)terminal->last_printed_row * terminal->columns +
				terminal->last_printed_column;

			if (cell->codepoint != 0) {
				if (cell->sequence_length != 0 &&
				    cell->sequence[cell->sequence_length - 1] != 0x200d &&
				    cell->sequence_length < TERMINAL_VT_CELL_SEQUENCE_MAX)
					cell->sequence[cell->sequence_length++] = codepoint;
				else if (cell->sequence_length == 0)
					cell->variation_selector = codepoint;
			}
		}
		return;
	}
	if (codepoint == 0x200d) {
		if (terminal->last_printed_valid) {
			terminal_vt_cell *cell = terminal->cells +
				(size_t)terminal->last_printed_row * terminal->columns +
				terminal->last_printed_column;

			if (cell->sequence_length < TERMINAL_VT_CELL_SEQUENCE_MAX &&
			    (gui_text_codepoint_is_emoji_presentation(cell->codepoint) ||
			     cell->variation_selector == 0xfe0f)) {
				cell->sequence[cell->sequence_length++] = codepoint;
				terminal->join_pending = 1;
			}
		}
		return;
	}
	if (terminal->join_pending && terminal->last_printed_valid) {
		terminal_vt_cell *cell = terminal->cells +
			(size_t)terminal->last_printed_row * terminal->columns +
			terminal->last_printed_column;

		if (cell->sequence_length < TERMINAL_VT_CELL_SEQUENCE_MAX) {
			cell->sequence[cell->sequence_length++] = codepoint;
			terminal->join_pending = 0;
			return;
		}
	}
	terminal->join_pending = 0;
	terminal->last_printed_valid = 0;
	if (width > terminal->columns)
		width = 1;
	if (width == 2 && terminal->cursor_column + 1 == terminal->columns) {
		if (terminal->line_wrap_enabled)
			terminal->wrap_pending = 1;
		else
			width = 1;
	}
	if (terminal->wrap_pending) {
		terminal->wrap_pending = 0;
		if (terminal->line_wrap_enabled) {
			terminal_vt_set_row_soft_wrapped(terminal->cells +
				(size_t)terminal->cursor_row * terminal->columns,
				terminal->columns, 1);
			terminal->cursor_column = 0;
			terminal_vt_line_feed(terminal);
		}
	}
	row = terminal->cursor_row;
	column = terminal->cursor_column;
	terminal_vt_clear_wide_at(terminal, row, column);
	if (width == 2)
		terminal_vt_clear_wide_at(terminal, row, column + 1);
	terminal->cells[(size_t)row * terminal->columns + column] = (terminal_vt_cell) {
			.codepoint = codepoint,
			.foreground = terminal->foreground,
			.background = terminal->background,
			.attributes = terminal->attributes,
				.flags = column + 1 == terminal->columns &&
				 terminal_vt_row_soft_wrapped(terminal->cells +
					 (size_t)row * terminal->columns, terminal->columns) ?
				 TERMINAL_VT_CELL_SOFT_WRAP : 0,
		};
	if (width == 2)
		terminal->cells[(size_t)row * terminal->columns + column + 1] =
			(terminal_vt_cell) {
				.foreground = terminal->foreground,
				.background = terminal->background,
				.attributes = terminal->attributes,
				.flags = TERMINAL_VT_CELL_WIDE_TRAIL |
					 (column + width == terminal->columns &&
					  terminal_vt_row_soft_wrapped(terminal->cells +
						  (size_t)row * terminal->columns,
						  terminal->columns) ?
					  TERMINAL_VT_CELL_SOFT_WRAP : 0),
			};
	if (column + width >= terminal->columns) {
		terminal->cursor_column = terminal->columns - 1;
		terminal->wrap_pending = terminal->line_wrap_enabled;
	} else {
		terminal->cursor_column += width;
	}
	terminal->last_printed_row = row;
	terminal->last_printed_column = column;
	terminal->last_printed_valid = 1;
}

static void terminal_vt_control(terminal_vt *terminal, uint8_t byte)
{
	terminal->last_printed_valid = 0;
	terminal->join_pending = 0;
	terminal->join_pending = 0;
	if (byte == 0x0e) {
		terminal->charset_g1_selected = 1;
		return;
	}
	if (byte == 0x0f) {
		terminal->charset_g1_selected = 0;
		return;
	}
	if (byte == '\r') {
		terminal->wrap_pending = 0;
		terminal->cursor_column = 0;
		return;
	}
	if (byte == '\n') {
		terminal->wrap_pending = 0;
		terminal_vt_set_row_soft_wrapped(terminal->cells +
			(size_t)terminal->cursor_row * terminal->columns,
			terminal->columns, 0);
		terminal_vt_line_feed(terminal);
		return;
	}
	if (byte == '\t') {
		terminal->wrap_pending = 0;
		for (uint32_t column = terminal->cursor_column + 1;
		     column < terminal->columns; column++) {
			if (column < sizeof(terminal->tab_stops) && terminal->tab_stops[column]) {
				terminal->cursor_column = column;
				return;
			}
		}
		terminal->cursor_column = terminal->columns - 1;
		return;
	}
	if (byte == '\b') {
		terminal->wrap_pending = 0;
		if (terminal->cursor_column != 0)
			terminal->cursor_column--;
	}
}

static void terminal_vt_reset_utf8(terminal_vt *terminal)
{
	terminal->utf8_codepoint = 0;
	terminal->utf8_minimum = 0;
	terminal->utf8_remaining = 0;
}

static uint32_t terminal_vt_charset_codepoint(const terminal_vt *terminal,
					      uint8_t byte)
{
	uint8_t charset = terminal->charset_g1_selected ?
		terminal->charset_g1 : terminal->charset_g0;

	if (charset != '0')
		return byte;
	switch (byte) {
	case 'q':
		return 0x2500;
	case 'x':
		return 0x2502;
	case 'l':
		return 0x250c;
	case 'k':
		return 0x2510;
	case 'm':
		return 0x2514;
	case 'j':
		return 0x2518;
	case 't':
		return 0x251c;
	case 'u':
		return 0x2524;
	case 'v':
		return 0x2534;
	case 'w':
		return 0x252c;
	case 'n':
		return 0x253c;
	case 'a':
		return 0x2592;
	case '`':
		return 0x2666;
	case 'f':
		return 0x00b0;
	case 'g':
		return 0x00b1;
	case 'h':
		return '#';
	case 'i':
		return 0x00b7;
	case 'o':
	case 'p':
		return '-';
	case 'r':
	case 's':
		return '_';
	case 'y':
		return '<';
	case 'z':
		return '>';
	case '{':
		return 0x03c0;
	case '|':
		return 0x2261;
	case '}':
		return 0x00a3;
	case '~':
		return 0x00b7;
	default:
		return byte;
	}
}

static void terminal_vt_reset_escape(terminal_vt *terminal)
{
	terminal->parser_state = TERMINAL_VT_STATE_TEXT;
	terminal->csi_parameter_count = 0;
	terminal->csi_ignored = 0;
	terminal->csi_private = 0;
	terminal->csi_secondary = 0;
	terminal->csi_intermediate = 0;
	terminal->csi_colon_parameters = 0;
	terminal->osc_command = 0;
	terminal->osc_title_bytes = 0;
	terminal->osc_separator_seen = 0;
	terminal->osc_ignored = 0;
}

static void terminal_vt_begin_csi(terminal_vt *terminal)
{
	terminal->parser_state = TERMINAL_VT_STATE_CSI;
	terminal->csi_parameter_count = 1;
	terminal->csi_ignored = 0;
	terminal->csi_private = 0;
	terminal->csi_secondary = 0;
	terminal->csi_intermediate = 0;
	terminal->csi_colon_parameters = 0;
	terminal->csi_parameters[0] = 0;
}

static void terminal_vt_begin_osc(terminal_vt *terminal)
{
	terminal->parser_state = TERMINAL_VT_STATE_OSC;
	terminal->osc_command = 0;
	terminal->osc_title_bytes = 0;
	terminal->osc_separator_seen = 0;
	terminal->osc_ignored = 0;
}

static void terminal_vt_save_cursor(terminal_vt *terminal)
{
	terminal->saved_cursor_row = terminal->cursor_row;
	terminal->saved_cursor_column = terminal->cursor_column;
	terminal->saved_wrap_pending = terminal->wrap_pending;
	terminal->saved_foreground = terminal->foreground;
	terminal->saved_background = terminal->background;
	terminal->saved_attributes = terminal->attributes;
}

static void terminal_vt_restore_cursor(terminal_vt *terminal)
{
	terminal_vt_set_cursor(terminal, terminal->saved_cursor_row,
			       terminal->saved_cursor_column);
	terminal->wrap_pending = terminal->saved_wrap_pending;
	terminal->foreground = terminal->saved_foreground;
	terminal->background = terminal->saved_background;
	terminal->attributes = terminal->saved_attributes;
}

static void terminal_vt_reset_rendition(terminal_vt *terminal)
{
	terminal->foreground = TERMINAL_VT_COLOR_DEFAULT;
	terminal->background = TERMINAL_VT_COLOR_DEFAULT;
	terminal->attributes = 0;
}

static uint32_t terminal_vt_csi_value(const terminal_vt *terminal,
				      uint8_t index)
{
	return index < terminal->csi_parameter_count ?
		terminal->csi_parameters[index] : 0;
}

static uint32_t terminal_vt_csi_count(const terminal_vt *terminal,
				      uint8_t index, uint32_t default_value)
{
	uint32_t value = terminal_vt_csi_value(terminal, index);

	return value == 0 ? default_value : value;
}

static void terminal_vt_clear_screen(terminal_vt *terminal, uint32_t mode)
{
	size_t cursor = (size_t)terminal->cursor_row * terminal->columns +
		terminal->cursor_column;
	size_t count = (size_t)terminal->rows * terminal->columns;

	if (mode == 0)
		terminal_vt_blank_cells(terminal->cells + cursor, count - cursor, terminal->background);
	else if (mode == 1)
		terminal_vt_blank_cells(terminal->cells, cursor + 1, terminal->background);
	else if (mode == 2)
		terminal_vt_blank_cells(terminal->cells, count, terminal->background);
	terminal_vt_repair_wide_cells(terminal);
}

static void terminal_vt_clear_line(terminal_vt *terminal, uint32_t mode)
{
	terminal_vt_cell *line = terminal->cells +
		(size_t)terminal->cursor_row * terminal->columns;

	if (mode == 0)
		terminal_vt_blank_cells(line + terminal->cursor_column,
			terminal->columns - terminal->cursor_column, terminal->background);
	else if (mode == 1)
		terminal_vt_blank_cells(line, terminal->cursor_column + 1, terminal->background);
	else if (mode == 2)
		terminal_vt_blank_cells(line, terminal->columns, terminal->background);
	terminal_vt_repair_wide_row(terminal, terminal->cursor_row);
}

static void terminal_vt_edit_lines(terminal_vt *terminal, uint32_t amount, int insert)
{
	terminal_vt_cell *start;
	uint32_t rows;
	size_t shift_cells;
	size_t move_cells;

	if (terminal->cursor_row < terminal->scroll_top ||
	    terminal->cursor_row > terminal->scroll_bottom)
		return;
	terminal->cursor_column = 0;
	terminal->wrap_pending = 0;
	rows = terminal->scroll_bottom - terminal->cursor_row + 1;
	if (amount > rows)
		amount = rows;
	start = terminal->cells + (size_t)terminal->cursor_row * terminal->columns;
	shift_cells = (size_t)amount * terminal->columns;
	move_cells = (size_t)(rows - amount) * terminal->columns;
	if (insert) {
		memmove(start + shift_cells, start, move_cells * sizeof(*start));
		terminal_vt_blank_cells(start, shift_cells, terminal->background);
	} else {
		memmove(start, start + shift_cells, move_cells * sizeof(*start));
		terminal_vt_blank_cells(start + move_cells, shift_cells, terminal->background);
	}
	terminal_vt_repair_wide_cells(terminal);
}

static void terminal_vt_set_cursor(terminal_vt *terminal, uint32_t row,
				   uint32_t column)
{
	uint32_t target_row = row >= terminal->rows ? terminal->rows - 1 : row;
	uint32_t target_column = column >= terminal->columns ?
		terminal->columns - 1 : column;
	if (!terminal->join_pending || !terminal->last_printed_valid ||
	    target_row != terminal->cursor_row ||
	    target_column != terminal->cursor_column) {
		terminal->last_printed_valid = 0;
		terminal->join_pending = 0;
	}
	terminal->wrap_pending = 0;
	terminal->cursor_row = target_row;
	terminal->cursor_column = target_column;
}

static void terminal_vt_clear_buffer(const terminal_vt *terminal,
				     terminal_vt_cell *cells)
{
	terminal_vt_blank_cells(cells, (size_t)terminal->rows * terminal->columns,
		TERMINAL_VT_COLOR_DEFAULT);
}

static void terminal_vt_enter_alternate(terminal_vt *terminal)
{
	if (terminal->using_alternate)
		return;
	/* DEC 1049 preserves the visible primary state before clearing the alt grid. */
	terminal->primary_cursor_row = terminal->cursor_row;
	terminal->primary_cursor_column = terminal->cursor_column;
	terminal->primary_wrap_pending = terminal->wrap_pending;
	terminal->primary_scroll_top = terminal->scroll_top;
	terminal->primary_scroll_bottom = terminal->scroll_bottom;
	terminal->primary_foreground = terminal->foreground;
	terminal->primary_background = terminal->background;
	terminal->primary_attributes = terminal->attributes;
	terminal->cells = terminal->alternate_cells;
	terminal->using_alternate = 1;
	terminal->view_offset = 0;
	terminal->cursor_row = 0;
	terminal->cursor_column = 0;
	terminal->wrap_pending = 0;
	terminal->scroll_top = 0;
	terminal->scroll_bottom = terminal->rows - 1;
	terminal_vt_reset_rendition(terminal);
	terminal_vt_clear_buffer(terminal, terminal->cells);
}

static void terminal_vt_leave_alternate(terminal_vt *terminal)
{
	if (!terminal->using_alternate)
		return;
	terminal->cells = terminal->primary_cells;
	terminal->using_alternate = 0;
	terminal->cursor_row = terminal->primary_cursor_row;
	terminal->cursor_column = terminal->primary_cursor_column;
	terminal->wrap_pending = terminal->primary_wrap_pending;
	terminal->scroll_top = terminal->primary_scroll_top;
	terminal->scroll_bottom = terminal->primary_scroll_bottom;
	terminal->foreground = terminal->primary_foreground;
	terminal->background = terminal->primary_background;
	terminal->attributes = terminal->primary_attributes;
}

static void terminal_vt_reset(terminal_vt *terminal)
{
	/* RIS makes both screens blank, then resumes on the primary screen. */
	terminal_vt_clear_buffer(terminal, terminal->primary_cells);
	terminal_vt_clear_buffer(terminal, terminal->alternate_cells);
	terminal->cells = terminal->primary_cells;
	terminal->using_alternate = 0;
	terminal->cursor_row = 0;
	terminal->view_offset = 0;
	terminal->cursor_column = 0;
	terminal->scroll_top = 0;
	terminal->scroll_bottom = terminal->rows - 1;
	terminal->application_cursor = 0;
	terminal->mouse_tracking = 0;
	terminal->mouse_sgr = 0;
	terminal->line_wrap_enabled = terminal->line_wrap_default;
	terminal->wrap_pending = 0;
	terminal->last_printed_valid = 0;
	terminal->cursor_visible = 1;
	terminal->cursor_shape = TERMINAL_VT_CURSOR_BLOCK;
	terminal->cursor_blink = 1;
	terminal->charset_g0 = 'B';
	terminal->charset_g1 = 'B';
	terminal->charset_target = 0;
	terminal->charset_g1_selected = 0;
	terminal_vt_reset_rendition(terminal);
	terminal_vt_save_cursor(terminal);
	terminal_vt_reset_utf8(terminal);
	terminal_vt_reset_escape(terminal);
	terminal->response_bytes = 0;
	for (uint32_t column = 0; column < sizeof(terminal->tab_stops); column++)
		terminal->tab_stops[column] = column != 0 && column % 8 == 0;
}

static void terminal_vt_queue_response(terminal_vt *terminal, const void *bytes,
				       size_t byte_count)
{
	if (byte_count > TERMINAL_VT_RESPONSE_BYTES - terminal->response_bytes)
		byte_count = TERMINAL_VT_RESPONSE_BYTES - terminal->response_bytes;
	memcpy(terminal->response + terminal->response_bytes, bytes, byte_count);
	terminal->response_bytes += byte_count;
}

static void terminal_vt_queue_device_attributes(terminal_vt *terminal,
						uint8_t secondary)
{
	static const uint8_t primary[] = "\x1b[?6c";
	static const uint8_t secondary_response[] = "\x1b[>0;0;0c";

	terminal_vt_queue_response(terminal, secondary ? secondary_response : primary,
		secondary ? sizeof(secondary_response) - 1 : sizeof(primary) - 1);
}

static void terminal_vt_queue_device_status(terminal_vt *terminal, uint32_t status)
{
	char response[16];
	int byte_count;

	if (status == 5) {
		terminal_vt_queue_response(terminal, "\x1b[0n", 4);
		return;
	}
	if (status != 6)
		return;
	byte_count = snprintf(response, sizeof(response), "\x1b[%u;%uR",
		terminal->cursor_row + 1, terminal->cursor_column + 1);
	if (byte_count > 0 && (size_t)byte_count < sizeof(response))
		terminal_vt_queue_response(terminal, response, byte_count);
}

size_t terminal_vt_take_response(terminal_vt *terminal, uint8_t *bytes,
				 size_t byte_count)
{
	size_t count = terminal->response_bytes < byte_count ?
		terminal->response_bytes : byte_count;

	if (count != 0) {
		memcpy(bytes, terminal->response, count);
		memmove(terminal->response, terminal->response + count,
			terminal->response_bytes - count);
		terminal->response_bytes -= count;
	}
	return count;
}

static void terminal_vt_set_scroll_region(terminal_vt *terminal)
{
	uint32_t top = terminal_vt_csi_count(terminal, 0, 1);
	uint32_t bottom = terminal_vt_csi_count(terminal, 1, terminal->rows);

	if (top == 0 || bottom > terminal->rows || top >= bottom)
		return;
	terminal->scroll_top = top - 1;
	terminal->scroll_bottom = bottom - 1;
	terminal_vt_set_cursor(terminal, 0, 0);
}

static int terminal_vt_set_direct_color(const terminal_vt *terminal, uint8_t index,
					uint32_t *color, uint8_t *consumed)
{
	uint8_t rgb_index;

	if (index + 1 >= terminal->csi_parameter_count ||
	    terminal_vt_csi_value(terminal, index + 1) != 2)
		return 0;
	rgb_index = index + 2;
	/* Colon-form SGR permits an empty color-space field before RGB. */
	if (rgb_index < terminal->csi_parameter_count &&
	    (terminal->csi_colon_parameters & (1U << rgb_index)) != 0 &&
	    terminal_vt_csi_value(terminal, rgb_index) == 0)
		rgb_index++;
	if (rgb_index + 2 >= terminal->csi_parameter_count ||
	    terminal_vt_csi_value(terminal, rgb_index) > UINT8_MAX ||
	    terminal_vt_csi_value(terminal, rgb_index + 1) > UINT8_MAX ||
	    terminal_vt_csi_value(terminal, rgb_index + 2) > UINT8_MAX)
		return 0;
	*color = TERMINAL_VT_COLOR_RGB_TAG |
		(terminal_vt_csi_value(terminal, rgb_index) << 16) |
		(terminal_vt_csi_value(terminal, rgb_index + 1) << 8) |
		terminal_vt_csi_value(terminal, rgb_index + 2);
	*consumed = rgb_index + 3 - index;
	return 1;
}

static void terminal_vt_set_sgr(terminal_vt *terminal)
{
	for (uint8_t index = 0; index < terminal->csi_parameter_count; index++) {
		uint32_t parameter = terminal_vt_csi_value(terminal, index);

		if (parameter == 0)
			terminal_vt_reset_rendition(terminal);
		else if (parameter == 1)
			terminal->attributes |= TERMINAL_VT_ATTRIBUTE_BOLD;
		else if (parameter == 4)
			terminal->attributes |= TERMINAL_VT_ATTRIBUTE_UNDERLINE;
		else if (parameter == 7)
			terminal->attributes |= TERMINAL_VT_ATTRIBUTE_INVERSE;
		else if (parameter == 22)
			terminal->attributes &= ~TERMINAL_VT_ATTRIBUTE_BOLD;
		else if (parameter == 24)
			terminal->attributes &= ~TERMINAL_VT_ATTRIBUTE_UNDERLINE;
		else if (parameter == 27)
			terminal->attributes &= ~TERMINAL_VT_ATTRIBUTE_INVERSE;
		else if (parameter >= 30 && parameter <= 37)
			terminal->foreground = parameter - 30;
		else if (parameter == 39)
			terminal->foreground = TERMINAL_VT_COLOR_DEFAULT;
		else if (parameter >= 40 && parameter <= 47)
			terminal->background = parameter - 40;
		else if (parameter == 49)
			terminal->background = TERMINAL_VT_COLOR_DEFAULT;
		else if (parameter >= 90 && parameter <= 97)
			terminal->foreground = parameter - 90 + 8;
		else if (parameter >= 100 && parameter <= 107)
			terminal->background = parameter - 100 + 8;
		else if (parameter == 38 || parameter == 48) {
			uint32_t color;
			uint8_t consumed;

			if (terminal_vt_set_direct_color(terminal, index, &color, &consumed)) {
				if (parameter == 38)
					terminal->foreground = color;
				else
					terminal->background = color;
				index += consumed - 1;
			}
		}
	}
}

static void terminal_vt_execute_private_csi(terminal_vt *terminal,
					    uint8_t final)
{
	if (final != 'h' && final != 'l')
		return;
	for (uint8_t index = 0; index < terminal->csi_parameter_count; index++) {
		uint32_t parameter = terminal_vt_csi_value(terminal, index);

		if (parameter == 1)
			terminal->application_cursor = final == 'h';
		else if (parameter == 7) {
			terminal->line_wrap_enabled = final == 'h';
			if (!terminal->line_wrap_enabled)
				terminal->wrap_pending = 0;
		} else if (parameter == 12)
			terminal->cursor_blink = final == 'h';
		else if (parameter == 25)
			terminal->cursor_visible = final == 'h';
		else if (parameter == 1000 || parameter == 1002 || parameter == 1003) {
			if (final == 'h')
				terminal->mouse_tracking = parameter;
			else if (terminal->mouse_tracking == parameter)
				terminal->mouse_tracking = 0;
		} else if (parameter == 1006)
			terminal->mouse_sgr = final == 'h';
		else if (parameter == 1049 && final == 'h')
			terminal_vt_enter_alternate(terminal);
		else if (parameter == 1049 && final == 'l')
			terminal_vt_leave_alternate(terminal);
	}
}

static void terminal_vt_execute_csi(terminal_vt *terminal, uint8_t final)
{
	uint32_t amount;

	if (terminal->join_pending &&
	    (terminal->csi_intermediate != 0 || terminal->csi_secondary ||
	     terminal->csi_private ||
	     (final != 'm' && final != 'G' && final != 'd' &&
	      final != 'H' && final != 'f'))) {
		terminal->last_printed_valid = 0;
		terminal->join_pending = 0;
	}
	if (terminal->csi_intermediate != 0) {
		uint32_t style = terminal_vt_csi_value(terminal, 0);

		if (terminal->csi_intermediate == ' ' && final == 'q' &&
		    terminal->csi_parameter_count == 1 && !terminal->csi_colon_parameters &&
		    !terminal->csi_private && !terminal->csi_secondary && style <= 6) {
			terminal->cursor_shape = style <= 2 ? TERMINAL_VT_CURSOR_BLOCK :
				style <= 4 ? TERMINAL_VT_CURSOR_UNDERLINE : TERMINAL_VT_CURSOR_BAR;
			terminal->cursor_blink = style == 0 || (style & 1);
		}
		return;
	}
	if (terminal->csi_secondary) {
		if (final == 'c')
			terminal_vt_queue_device_attributes(terminal, 1);
		return;
	}
	if (terminal->csi_private) {
		terminal_vt_execute_private_csi(terminal, final);
		return;
	}
	switch (final) {
	case 'A':
		terminal->wrap_pending = 0;
		amount = terminal_vt_csi_count(terminal, 0, 1);
		terminal->cursor_row = amount > terminal->cursor_row ? 0 :
			terminal->cursor_row - amount;
		break;
	case 'B':
		terminal->wrap_pending = 0;
		amount = terminal_vt_csi_count(terminal, 0, 1);
		terminal->cursor_row = amount >= terminal->rows - terminal->cursor_row ?
			terminal->rows - 1 : terminal->cursor_row + amount;
		break;
	case 'C':
		terminal->wrap_pending = 0;
		amount = terminal_vt_csi_count(terminal, 0, 1);
		terminal->cursor_column = amount >=
			terminal->columns - terminal->cursor_column ?
			terminal->columns - 1 : terminal->cursor_column + amount;
		break;
	case 'D':
		terminal->wrap_pending = 0;
		amount = terminal_vt_csi_count(terminal, 0, 1);
		terminal->cursor_column = amount > terminal->cursor_column ? 0 :
			terminal->cursor_column - amount;
		break;
	case 'G':
		terminal_vt_set_cursor(terminal, terminal->cursor_row,
			terminal_vt_csi_count(terminal, 0, 1) - 1);
		break;
	case 'd':
		terminal_vt_set_cursor(terminal,
			terminal_vt_csi_count(terminal, 0, 1) - 1,
			terminal->cursor_column);
		break;
	case 'H':
	case 'f':
		terminal_vt_set_cursor(terminal,
			terminal_vt_csi_count(terminal, 0, 1) - 1,
			terminal_vt_csi_count(terminal, 1, 1) - 1);
		break;
	case 'J':
		terminal->wrap_pending = 0;
		terminal_vt_clear_screen(terminal, terminal_vt_csi_value(terminal, 0));
		break;
	case 'K':
		terminal->wrap_pending = 0;
		terminal_vt_clear_line(terminal, terminal_vt_csi_value(terminal, 0));
		break;
	case 'L':
	case 'M':
		terminal_vt_edit_lines(terminal, terminal_vt_csi_count(terminal, 0, 1), final == 'L');
		break;
	case 'S':
		amount = terminal_vt_csi_count(terminal, 0, 1);
		if (amount > terminal->scroll_bottom - terminal->scroll_top + 1)
			amount = terminal->scroll_bottom - terminal->scroll_top + 1;
		for (uint32_t line = 0; line < amount; line++)
			terminal_vt_scroll_region(terminal);
		break;
	case 'X':
		terminal->wrap_pending = 0;
		amount = terminal_vt_csi_count(terminal, 0, 1);
		if (amount > terminal->columns - terminal->cursor_column)
			amount = terminal->columns - terminal->cursor_column;
		terminal_vt_blank_cells(terminal->cells + (size_t)terminal->cursor_row * terminal->columns +
			terminal->cursor_column, amount, terminal->background);
		terminal_vt_repair_wide_row(terminal, terminal->cursor_row);
		break;
	case 'g':
		if (terminal_vt_csi_value(terminal, 0) == 0 &&
		    terminal->cursor_column < sizeof(terminal->tab_stops))
			terminal->tab_stops[terminal->cursor_column] = 0;
		else if (terminal_vt_csi_value(terminal, 0) == 3)
			memset(terminal->tab_stops, 0, sizeof(terminal->tab_stops));
		break;
	case 'm':
		terminal_vt_set_sgr(terminal);
		break;
	case 'c':
		terminal_vt_queue_device_attributes(terminal, 0);
		break;
	case 'n':
		terminal_vt_queue_device_status(terminal,
			terminal_vt_csi_value(terminal, 0));
		break;
	case 'r':
		terminal_vt_set_scroll_region(terminal);
		break;
	case 's':
		terminal_vt_save_cursor(terminal);
		break;
	case 'u':
		terminal_vt_restore_cursor(terminal);
		break;
	}
}

static void terminal_vt_feed_csi(terminal_vt *terminal, uint8_t byte)
{
	if (byte >= 0x20 && byte <= 0x2f) {
		if (byte != ' ' || terminal->csi_intermediate != 0)
			terminal->csi_ignored = 1;
		terminal->csi_intermediate = byte;
		return;
	}
	if (terminal->csi_intermediate != 0 && byte >= 0x30 && byte <= 0x3f) {
		terminal->csi_ignored = 1;
		return;
	}
	if (byte == '?' && terminal->csi_parameter_count == 1 &&
	    terminal->csi_parameters[0] == 0 && !terminal->csi_private) {
		terminal->csi_private = 1;
		return;
	}
	if (byte == '>' && terminal->csi_parameter_count == 1 &&
	    terminal->csi_parameters[0] == 0 && !terminal->csi_secondary) {
		terminal->csi_secondary = 1;
		return;
	}
	if (byte >= '0' && byte <= '9') {
		uint32_t *value;

		if (terminal->csi_ignored)
			return;
		value = &terminal->csi_parameters[terminal->csi_parameter_count - 1];
		if (*value <= (UINT32_MAX - (byte - '0')) / 10)
			*value = *value * 10 + byte - '0';
		else
			terminal->csi_ignored = 1;
		return;
	}
	if (byte == ';' || byte == ':') {
		if (terminal->csi_parameter_count == TERMINAL_VT_CSI_PARAMETERS)
			terminal->csi_ignored = 1;
		else if (!terminal->csi_ignored) {
			if (byte == ':')
				terminal->csi_colon_parameters |=
					1U << terminal->csi_parameter_count;
			terminal->csi_parameters[terminal->csi_parameter_count++] = 0;
		}
		return;
	}
	if (byte >= 0x20 && byte <= 0x3f) {
		terminal->csi_ignored = 1;
		return;
	}
	if (byte >= 0x40 && byte <= 0x7e && !terminal->csi_ignored)
		terminal_vt_execute_csi(terminal, byte);
	terminal_vt_reset_escape(terminal);
}

static void terminal_vt_finish_osc(terminal_vt *terminal)
{
	if (terminal->osc_separator_seen &&
	    (terminal->osc_command == 0 || terminal->osc_command == 2)) {
		memcpy(terminal->title, terminal->osc_title, terminal->osc_title_bytes);
		terminal->title_bytes = terminal->osc_title_bytes;
		terminal->title_changed = 1;
	}
	terminal_vt_reset_escape(terminal);
}

static void terminal_vt_feed_osc(terminal_vt *terminal, uint8_t byte)
{
	if (byte == 0x07) {
		terminal_vt_finish_osc(terminal);
		return;
	}
	if (byte == 0x1b) {
		terminal->parser_state = TERMINAL_VT_STATE_OSC_ESCAPE;
		return;
	}
	if (terminal->osc_ignored)
		return;
	if (!terminal->osc_separator_seen) {
		if (byte == ';') {
			terminal->osc_separator_seen = 1;
			return;
		}
		if (byte < '0' || byte > '9' ||
		    terminal->osc_command > (UINT32_MAX - (byte - '0')) / 10) {
			terminal->osc_ignored = 1;
			return;
		}
		terminal->osc_command = terminal->osc_command * 10 + byte - '0';
		return;
	}
	if (byte >= 0x20 && byte != 0x7f &&
	    terminal->osc_title_bytes < TERMINAL_VT_TITLE_BYTES)
		terminal->osc_title[terminal->osc_title_bytes++] = byte;
}

static void terminal_vt_feed_escape(terminal_vt *terminal, uint8_t byte)
{
	if (byte == '[')
		terminal_vt_begin_csi(terminal);
	else if (byte == ']')
		terminal_vt_begin_osc(terminal);
	else if (byte == '(' || byte == ')') {
		terminal->charset_target = byte == ')';
		terminal->parser_state = TERMINAL_VT_STATE_CHARSET;
	} else if (byte == 'H') {
		terminal_vt_reset_escape(terminal);
		if (terminal->cursor_column < sizeof(terminal->tab_stops))
			terminal->tab_stops[terminal->cursor_column] = 1;
	}
	else if (byte == '7') {
		terminal_vt_reset_escape(terminal);
		terminal_vt_save_cursor(terminal);
	} else if (byte == '8') {
		terminal_vt_reset_escape(terminal);
		terminal_vt_restore_cursor(terminal);
	} else if (byte == 'c') {
		terminal_vt_reset(terminal);
	}
	else {
		terminal_vt_reset_escape(terminal);
		if (byte == 0x1b)
			terminal->parser_state = TERMINAL_VT_STATE_ESCAPE;
	}
}

static void terminal_vt_feed_byte(terminal_vt *terminal, uint8_t byte)
{
again:
	if (terminal->utf8_remaining != 0) {
		if ((byte & 0xc0) == 0x80) {
			terminal->utf8_codepoint = terminal->utf8_codepoint << 6 |
				(byte & 0x3f);
			if (--terminal->utf8_remaining != 0)
				return;
			if (terminal->utf8_codepoint >= terminal->utf8_minimum &&
			    terminal->utf8_codepoint <= 0x10ffff &&
			    (terminal->utf8_codepoint < 0xd800 ||
			     terminal->utf8_codepoint > 0xdfff))
				terminal_vt_put(terminal, terminal->utf8_codepoint);
			else
				terminal_vt_put(terminal, TERMINAL_VT_REPLACEMENT);
			terminal_vt_reset_utf8(terminal);
			return;
		}
		/* Emit one replacement, then reprocess this byte as a new character. */
		terminal_vt_reset_utf8(terminal);
		terminal_vt_put(terminal, TERMINAL_VT_REPLACEMENT);
		goto again;
	}
	if (terminal->parser_state == TERMINAL_VT_STATE_ESCAPE) {
		terminal_vt_feed_escape(terminal, byte);
		return;
	}
	if (terminal->parser_state == TERMINAL_VT_STATE_CSI) {
		terminal_vt_feed_csi(terminal, byte);
		return;
	}
	if (terminal->parser_state == TERMINAL_VT_STATE_OSC) {
		terminal_vt_feed_osc(terminal, byte);
		return;
	}
	if (terminal->parser_state == TERMINAL_VT_STATE_OSC_ESCAPE) {
		if (byte == '\\')
			terminal_vt_finish_osc(terminal);
		else {
			terminal_vt_reset_escape(terminal);
			goto again;
		}
		return;
	}
	if (terminal->parser_state == TERMINAL_VT_STATE_CHARSET) {
		if (byte >= 0x20 && byte <= 0x7e) {
			if (terminal->charset_target)
				terminal->charset_g1 = byte;
			else
				terminal->charset_g0 = byte;
		}
		terminal_vt_reset_escape(terminal);
		return;
	}
	if (byte == 0x1b) {
		/* Vim may address the next cell between a ZWJ and its emoji. */
		if (!terminal->join_pending)
			terminal->last_printed_valid = 0;
		terminal->parser_state = TERMINAL_VT_STATE_ESCAPE;
		return;
	}

	if (byte < 0x20 || byte == 0x7f) {
		terminal_vt_control(terminal, byte);
		return;
	}
	if (byte < 0x80) {
		terminal_vt_put(terminal, terminal_vt_charset_codepoint(terminal, byte));
		return;
	}
	if (byte >= 0xc2 && byte <= 0xdf) {
		terminal->utf8_codepoint = byte & 0x1f;
		terminal->utf8_minimum = 0x80;
		terminal->utf8_remaining = 1;
		return;
	}
	if (byte >= 0xe0 && byte <= 0xef) {
		terminal->utf8_codepoint = byte & 0x0f;
		terminal->utf8_minimum = 0x800;
		terminal->utf8_remaining = 2;
		return;
	}
	if (byte >= 0xf0 && byte <= 0xf4) {
		terminal->utf8_codepoint = byte & 0x07;
		terminal->utf8_minimum = 0x10000;
		terminal->utf8_remaining = 3;
		return;
	}
	terminal_vt_put(terminal, TERMINAL_VT_REPLACEMENT);
}

int terminal_vt_init(terminal_vt *terminal, terminal_vt_cell *primary_cells,
		     terminal_vt_cell *alternate_cells, uint32_t rows,
		     uint32_t columns)
{
	if (terminal == NULL || primary_cells == NULL || alternate_cells == NULL ||
	    primary_cells == alternate_cells || rows == 0 || columns == 0 ||
	    rows > SIZE_MAX / columns / sizeof(*primary_cells))
		return -1;
	*terminal = (terminal_vt) {
		.cells = primary_cells,
		.primary_cells = primary_cells,
		.alternate_cells = alternate_cells,
		.rows = rows,
		.columns = columns,
		.line_wrap_enabled = 1,
		.line_wrap_default = 1,
	};
	terminal_vt_reset(terminal);
	return 0;
}

int terminal_vt_set_scrollback(terminal_vt *terminal,
			       terminal_vt_cell *scrollback_cells,
			       uint32_t scrollback_lines)
{
	if (terminal == NULL || (scrollback_lines != 0 && scrollback_cells == NULL) ||
	    scrollback_lines > SIZE_MAX / terminal->columns / sizeof(*scrollback_cells))
		return -1;
	terminal->scrollback_cells = scrollback_cells;
	terminal->scrollback_lines = scrollback_lines;
	terminal->scrollback_head = 0;
	terminal->scrollback_count = 0;
	terminal->view_offset = 0;
	if (scrollback_lines != 0)
		terminal_vt_blank_cells(scrollback_cells, (size_t)scrollback_lines * terminal->columns,
			TERMINAL_VT_COLOR_DEFAULT);
	return 0;
}

static void terminal_vt_copy_resize_cells(terminal_vt_cell *destination,
					  uint32_t destination_columns,
					  const terminal_vt_cell *source,
					  uint32_t source_rows,
					  uint32_t source_columns,
					  uint32_t rows, uint32_t columns)
{
	uint32_t copied_rows = source_rows < rows ? source_rows : rows;
	uint32_t copied_columns = source_columns < columns ? source_columns : columns;

	for (uint32_t row = 0; row < copied_rows; row++)
		memcpy(destination + (size_t)row * destination_columns,
		       source + (size_t)row * source_columns,
		       (size_t)copied_columns * sizeof(*source));
}

static uint32_t terminal_vt_row_used_columns(const terminal_vt_cell *row,
					     uint32_t columns)
{
	while (columns != 0 && row[columns - 1].codepoint == 0 &&
	       !(row[columns - 1].flags & TERMINAL_VT_CELL_WIDE_TRAIL))
		columns--;
	return columns;
}

typedef struct {
	size_t source_row;
	size_t output_row;
	uint32_t source_column;
	uint32_t output_column;
	uint8_t source_wrap_pending;
	uint8_t output_wrap_pending;
	uint8_t mapped;
} terminal_vt_resize_position;

static const terminal_vt_cell *terminal_vt_resize_source_row(
	const terminal_vt *terminal, size_t row)
{
	if (row < terminal->scrollback_count) {
		size_t source_row = ((size_t)terminal->scrollback_head + row) %
			terminal->scrollback_lines;

		return terminal->scrollback_cells +
			(size_t)source_row * terminal->columns;
	}
	return terminal->primary_cells +
		(row - terminal->scrollback_count) * terminal->columns;
}

static void terminal_vt_map_resize_position(terminal_vt_resize_position *position,
					    size_t line_start,
					    size_t cell_offset,
					    size_t line_length,
					    int line_end,
					    uint32_t columns)
{
	position->output_row = line_start + cell_offset / columns;
	position->output_column = (uint32_t)(cell_offset % columns);
	position->output_wrap_pending = 0;
	if ((position->source_wrap_pending ||
	     (line_end && cell_offset == line_length)) && cell_offset != 0 &&
	    position->output_column == 0) {
		position->output_row--;
		position->output_column = columns - 1;
		position->output_wrap_pending = 1;
	}
	position->mapped = 1;
}

static int terminal_vt_reflow_primary(terminal_vt_cell *destination,
				      size_t destination_rows,
				      uint32_t destination_columns,
				      const terminal_vt *terminal,
				      terminal_vt_resize_position *first_position,
				      terminal_vt_resize_position *second_position,
				      size_t *output_rows)
{
	size_t source_rows = (size_t)terminal->scrollback_count + terminal->rows;
	size_t source_row = 0;
	size_t output_row = 0;

	for (size_t index = 0; index < destination_rows * destination_columns; index++)
		destination[index] = (terminal_vt_cell) {
			.foreground = TERMINAL_VT_COLOR_DEFAULT,
			.background = TERMINAL_VT_COLOR_DEFAULT,
		};

	while (source_row < source_rows) {
		size_t line_start = output_row;
		size_t line_offset = 0;
		size_t first_offset = 0;
		size_t second_offset = 0;
		uint32_t output_column = 0;
		int first_in_line = 0;
		int second_in_line = 0;

		for (;;) {
			const terminal_vt_cell *row =
				terminal_vt_resize_source_row(terminal, source_row);
			int soft_wrapped = terminal_vt_row_soft_wrapped(row,
				terminal->columns);
			uint32_t used_columns = soft_wrapped ? terminal->columns :
				terminal_vt_row_used_columns(row, terminal->columns);

			if (first_position != NULL && !first_position->mapped &&
			    first_position->source_row == source_row) {
				first_offset = line_offset + first_position->source_column +
					(first_position->source_wrap_pending ? 1U : 0U);
				if (used_columns < first_position->source_column +
				    (first_position->source_wrap_pending ? 1U : 0U))
					used_columns = first_position->source_column +
						(first_position->source_wrap_pending ? 1U : 0U);
				first_in_line = 1;
			}
			if (second_position != NULL && !second_position->mapped &&
			    second_position->source_row == source_row) {
				second_offset = line_offset + second_position->source_column +
					(second_position->source_wrap_pending ? 1U : 0U);
				if (used_columns < second_position->source_column +
				    (second_position->source_wrap_pending ? 1U : 0U))
					used_columns = second_position->source_column +
						(second_position->source_wrap_pending ? 1U : 0U);
				second_in_line = 1;
			}

			for (uint32_t column = 0; column < used_columns; column++) {
				terminal_vt_cell cell = row[column];
				uint32_t cell_width;

				if (cell.flags & TERMINAL_VT_CELL_WIDE_TRAIL)
					continue;
				cell_width = cell.codepoint != 0 ?
					gui_text_codepoint_columns(cell.codepoint) : 1;
				if (cell_width > destination_columns ||
				    (cell_width == 2 && (column + 1 >= used_columns ||
				     !(row[column + 1].flags &
				       TERMINAL_VT_CELL_WIDE_TRAIL))))
					cell_width = 1;
				if (output_column + cell_width > destination_columns) {
					terminal_vt_set_row_soft_wrapped(destination +
						(size_t)output_row * destination_columns,
						destination_columns, 1);
					output_row++;
					output_column = 0;
					if (output_row >= destination_rows)
						return -1;
				}
				cell.flags &= (uint8_t)~TERMINAL_VT_CELL_SOFT_WRAP;
				destination[(size_t)output_row * destination_columns +
					output_column] = cell;
				if (cell_width == 2) {
					terminal_vt_cell trail = row[++column];

					trail.flags &= (uint8_t)~TERMINAL_VT_CELL_SOFT_WRAP;
					destination[(size_t)output_row * destination_columns +
						output_column + 1] = trail;
				}
				output_column += cell_width;
			}
			line_offset += used_columns;
			source_row++;
			if (!soft_wrapped || source_row == source_rows)
				break;
		}

		if (first_in_line)
			terminal_vt_map_resize_position(first_position, line_start,
				first_offset, line_offset,
				first_position->source_row + 1 == source_row,
				destination_columns);
		if (second_in_line)
			terminal_vt_map_resize_position(second_position, line_start,
				second_offset, line_offset,
				second_position->source_row + 1 == source_row,
				destination_columns);
		output_row++;
		if (output_row > destination_rows)
			return -1;
	}
	*output_rows = output_row;
	return 0;
}

int terminal_vt_resize(terminal_vt *terminal, terminal_vt_cell *primary_cells,
		       terminal_vt_cell *alternate_cells,
		       terminal_vt_cell *scrollback_cells,
		       uint32_t scrollback_lines, uint32_t rows, uint32_t columns)
{
	terminal_vt resized;
	size_t cell_count;
	size_t destination_rows;
	size_t output_rows;
	size_t visible_rows;
	size_t first_visible_row;
	size_t scrollback_count;
	terminal_vt_cell *reflow_cells;
	terminal_vt_resize_position primary_position = { 0 };
	terminal_vt_resize_position saved_position = { 0 };
	int primary_cursor_active;

	if (terminal == NULL || primary_cells == NULL || alternate_cells == NULL ||
	    primary_cells == alternate_cells || rows == 0 || columns == 0 ||
	    rows > SIZE_MAX / columns / sizeof(*primary_cells) ||
	    (scrollback_lines != 0 && scrollback_cells == NULL) ||
	    scrollback_lines > SIZE_MAX / columns / sizeof(*scrollback_cells) ||
	    scrollback_lines > SIZE_MAX - rows ||
	    terminal->scrollback_count > SIZE_MAX - terminal->rows ||
	    (terminal->scrollback_count != 0 &&
	     (terminal->scrollback_cells == NULL || terminal->scrollback_lines == 0)))
		return -1;
	if ((size_t)terminal->scrollback_count + terminal->rows >
	    SIZE_MAX / terminal->columns)
		return -1;
	cell_count = (size_t)rows * columns;
	destination_rows = (size_t)rows + scrollback_lines;
	if (destination_rows > SIZE_MAX / columns / sizeof(*reflow_cells))
		return -1;
	reflow_cells = malloc(destination_rows * columns * sizeof(*reflow_cells));
	if (reflow_cells == NULL)
		return -1;
	terminal_vt_blank_cells(primary_cells, cell_count, TERMINAL_VT_COLOR_DEFAULT);
	terminal_vt_blank_cells(alternate_cells, cell_count, TERMINAL_VT_COLOR_DEFAULT);
	if (scrollback_lines != 0)
		terminal_vt_blank_cells(scrollback_cells,
			(size_t)scrollback_lines * columns, TERMINAL_VT_COLOR_DEFAULT);
	primary_cursor_active = !terminal->using_alternate;
	primary_position.source_row = terminal->scrollback_count +
		(primary_cursor_active ?
		 (terminal->cursor_row < terminal->rows ? terminal->cursor_row : terminal->rows - 1) :
		 (terminal->primary_cursor_row < terminal->rows ?
		  terminal->primary_cursor_row : terminal->rows - 1));
	primary_position.source_column = primary_cursor_active ?
		(terminal->cursor_column < terminal->columns ? terminal->cursor_column :
		 terminal->columns - 1) :
		(terminal->primary_cursor_column < terminal->columns ?
		 terminal->primary_cursor_column : terminal->columns - 1);
	primary_position.source_wrap_pending = primary_cursor_active ?
		terminal->wrap_pending : terminal->primary_wrap_pending;
	if (primary_cursor_active) {
		saved_position.source_row = terminal->scrollback_count +
			(terminal->saved_cursor_row < terminal->rows ?
			 terminal->saved_cursor_row : terminal->rows - 1);
		saved_position.source_column = terminal->saved_cursor_column <
			terminal->columns ? terminal->saved_cursor_column : terminal->columns - 1;
		saved_position.source_wrap_pending = terminal->saved_wrap_pending;
	}
	if (terminal_vt_reflow_primary(reflow_cells, destination_rows, columns,
		terminal, &primary_position,
		primary_cursor_active ? &saved_position : NULL, &output_rows) < 0 ||
	    output_rows > destination_rows) {
		free(reflow_cells);
		return -1;
	}
	terminal_vt_copy_resize_cells(alternate_cells, columns, terminal->alternate_cells,
		terminal->rows, terminal->columns, rows, columns);
	scrollback_count = output_rows > rows ? output_rows - rows : 0;
	visible_rows = output_rows - scrollback_count;
	first_visible_row = scrollback_count;
	for (size_t line = 0; line < scrollback_count; line++)
		memcpy(scrollback_cells + line * columns,
			reflow_cells + line * columns,
			(size_t)columns * sizeof(*reflow_cells));
	for (size_t line = 0; line < visible_rows; line++)
		memcpy(primary_cells + line * columns,
			reflow_cells + (first_visible_row + line) * columns,
			(size_t)columns * sizeof(*reflow_cells));
	free(reflow_cells);
	resized = *terminal;
	resized.cells = primary_cells;
	resized.rows = rows;
	resized.columns = columns;
	terminal_vt_repair_wide_cells(&resized);
	resized.cells = alternate_cells;
	terminal_vt_repair_wide_cells(&resized);
	if (scrollback_count != 0) {
		resized = *terminal;
		resized.cells = scrollback_cells;
		resized.rows = (uint32_t)scrollback_count;
		resized.columns = columns;
		terminal_vt_repair_wide_cells(&resized);
	}
	resized = *terminal;
	resized.cells = terminal->using_alternate ? alternate_cells : primary_cells;
	resized.primary_cells = primary_cells;
	resized.alternate_cells = alternate_cells;
	resized.rows = rows;
	resized.columns = columns;
	resized.scrollback_cells = scrollback_cells;
	resized.scrollback_lines = scrollback_lines;
	resized.scrollback_head = 0;
	resized.scrollback_count = (uint32_t)scrollback_count;
	if (resized.view_offset > scrollback_count)
		resized.view_offset = (uint32_t)scrollback_count;
	for (uint32_t column = terminal->columns;
	     column < columns && column < sizeof(resized.tab_stops); column++)
		resized.tab_stops[column] = column != 0 && column % 8 == 0;
	if (primary_cursor_active) {
		resized.cursor_row = primary_position.output_row < first_visible_row ? 0 :
			(uint32_t)(primary_position.output_row - first_visible_row);
		if (resized.cursor_row >= rows)
			resized.cursor_row = rows - 1;
		resized.cursor_column = primary_position.output_column;
		resized.wrap_pending = primary_position.output_wrap_pending;
		resized.saved_cursor_row = saved_position.output_row < first_visible_row ? 0 :
			(uint32_t)(saved_position.output_row - first_visible_row);
		if (resized.saved_cursor_row >= rows)
			resized.saved_cursor_row = rows - 1;
		resized.saved_cursor_column = saved_position.output_column;
		resized.saved_wrap_pending = saved_position.output_wrap_pending;
	} else {
		resized.cursor_row = resized.cursor_row < rows ? resized.cursor_row : rows - 1;
		resized.cursor_column = resized.cursor_column < columns ?
			resized.cursor_column : columns - 1;
		resized.wrap_pending = 0;
		resized.saved_cursor_row = resized.saved_cursor_row < rows ?
			resized.saved_cursor_row : rows - 1;
		resized.saved_cursor_column = resized.saved_cursor_column < columns ?
			resized.saved_cursor_column : columns - 1;
		resized.saved_wrap_pending = 0;
		resized.primary_cursor_row = primary_position.output_row < first_visible_row ? 0 :
			(uint32_t)(primary_position.output_row - first_visible_row);
		if (resized.primary_cursor_row >= rows)
			resized.primary_cursor_row = rows - 1;
		resized.primary_cursor_column = primary_position.output_column;
		resized.primary_wrap_pending = primary_position.output_wrap_pending;
	}
	/* Old margins cannot describe the new grid, so reset them to full screen. */
	resized.scroll_top = 0;
	resized.scroll_bottom = rows - 1;
	resized.primary_scroll_top = 0;
	resized.primary_scroll_bottom = rows - 1;
	resized.last_printed_valid = 0;
	*terminal = resized;
	return 0;
}

const terminal_vt_cell *terminal_vt_scrollback_line(const terminal_vt *terminal,
					     uint32_t line)
{
	if (terminal == NULL || line >= terminal->scrollback_count)
		return NULL;
	return terminal->scrollback_cells +
		(size_t)((terminal->scrollback_head + line) % terminal->scrollback_lines) *
		terminal->columns;
}

int terminal_vt_scroll_view(terminal_vt *terminal, int lines)
{
	int64_t offset = (int64_t)terminal->view_offset + lines;

	if (terminal->using_alternate)
		return 0;
	if (offset < 0)
		offset = 0;
	if (offset > terminal->scrollback_count)
		offset = terminal->scrollback_count;
	if (offset == terminal->view_offset)
		return 0;
	terminal->view_offset = offset;
	return 1;
}

const terminal_vt_cell *terminal_vt_view_line(const terminal_vt *terminal, uint32_t row)
{
	if (row < terminal->view_offset)
		return terminal_vt_scrollback_line(terminal,
			terminal->scrollback_count - terminal->view_offset + row);
	return terminal->cells + (size_t)(row - terminal->view_offset) * terminal->columns;
}

int terminal_vt_take_title(terminal_vt *terminal, const uint8_t **title,
			   uint16_t *title_bytes)
{
	if (terminal == NULL || title == NULL || title_bytes == NULL || !terminal->title_changed)
		return 0;
	*title = terminal->title;
	*title_bytes = terminal->title_bytes;
	terminal->title_changed = 0;
	return 1;
}

void terminal_vt_feed(terminal_vt *terminal, const uint8_t *bytes,
		      size_t byte_count)
{
	for (size_t index = 0; index < byte_count; index++)
		terminal_vt_feed_byte(terminal, bytes[index]);
}
