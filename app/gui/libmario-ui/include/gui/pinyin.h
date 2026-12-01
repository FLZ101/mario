#ifndef GUI_PINYIN_H
#define GUI_PINYIN_H

#include <stddef.h>

#define GUI_PINYIN_INPUT_MAX 64U
#define GUI_PINYIN_PAGE_SIZE 9U
#define GUI_PINYIN_CANDIDATE_MAX 27U
#define GUI_PINYIN_TEXT_MAX_BYTES 256U
#define GUI_PINYIN_DEFAULT_MVP_DICTIONARY "/usr/share/mario/pinyin-chars.tsv"
#define GUI_PINYIN_DEFAULT_RIME_DATA "/usr/share/mario/rime"

#ifdef GUI_PINYIN_USE_RIME
#define GUI_PINYIN_DEFAULT_DICTIONARY GUI_PINYIN_DEFAULT_RIME_DATA
#else
#define GUI_PINYIN_DEFAULT_DICTIONARY GUI_PINYIN_DEFAULT_MVP_DICTIONARY
#endif

typedef struct gui_pinyin_engine gui_pinyin_engine;

gui_pinyin_engine *gui_pinyin_engine_create(const char *dictionary_path);
void gui_pinyin_engine_destroy(gui_pinyin_engine *engine);
size_t gui_pinyin_engine_memory_bytes(void);
int gui_pinyin_engine_append(gui_pinyin_engine *engine, char input);
int gui_pinyin_engine_backspace(gui_pinyin_engine *engine);
void gui_pinyin_engine_reset(gui_pinyin_engine *engine);
const char *gui_pinyin_engine_input(const gui_pinyin_engine *engine);
size_t gui_pinyin_engine_candidate_count(const gui_pinyin_engine *engine);
size_t gui_pinyin_engine_page_index(const gui_pinyin_engine *engine);
size_t gui_pinyin_engine_page_count(const gui_pinyin_engine *engine);
size_t gui_pinyin_engine_visible_count(const gui_pinyin_engine *engine);
const char *gui_pinyin_engine_candidate(const gui_pinyin_engine *engine,
				       size_t visible_index);
int gui_pinyin_engine_select(gui_pinyin_engine *engine, size_t visible_index);
int gui_pinyin_engine_move_selection(gui_pinyin_engine *engine, int direction);
int gui_pinyin_engine_page(gui_pinyin_engine *engine, int direction);
const char *gui_pinyin_engine_selected(const gui_pinyin_engine *engine);

#endif
