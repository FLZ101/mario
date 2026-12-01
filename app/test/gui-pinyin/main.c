#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <gui/pinyin.h>

static void type(gui_pinyin_engine *engine, const char *input)
{
	for (size_t index = 0; input[index] != '\0'; index++)
		assert(gui_pinyin_engine_append(engine, input[index]));
}

static void test_candidates(gui_pinyin_engine *engine)
{
	type(engine, "nihao");
	assert(!strcmp(gui_pinyin_engine_input(engine), "nihao"));
	assert(gui_pinyin_engine_candidate_count(engine) > 1);
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "你好"));
	assert(!strcmp(gui_pinyin_engine_selected(engine), "你好"));
	gui_pinyin_engine_reset(engine);

	type(engine, "xian");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "先"));
	gui_pinyin_engine_reset(engine);
	type(engine, "xi'an");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "西安"));
	gui_pinyin_engine_reset(engine);

	type(engine, "woaini");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "我爱你"));
	gui_pinyin_engine_reset(engine);
	type(engine, "zhongguo");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "中国"));
	gui_pinyin_engine_reset(engine);
	type(engine, "nvsheng");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "女生"));
	gui_pinyin_engine_reset(engine);
	type(engine, "nv");
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "女"));
	gui_pinyin_engine_reset(engine);
}

static void test_paging(gui_pinyin_engine *engine)
{
	type(engine, "shi");
	assert(gui_pinyin_engine_candidate_count(engine) == GUI_PINYIN_CANDIDATE_MAX);
	assert(gui_pinyin_engine_page_count(engine) == 3);
	assert(gui_pinyin_engine_visible_count(engine) == GUI_PINYIN_PAGE_SIZE);
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "是"));
	assert(gui_pinyin_engine_select(engine, 2));
	assert(!strcmp(gui_pinyin_engine_selected(engine),
		gui_pinyin_engine_candidate(engine, 2)));
	assert(gui_pinyin_engine_page(engine, 1));
	assert(gui_pinyin_engine_page_index(engine) == GUI_PINYIN_PAGE_SIZE);
	assert(gui_pinyin_engine_visible_count(engine) == GUI_PINYIN_PAGE_SIZE);
	assert(!strcmp(gui_pinyin_engine_selected(engine),
		gui_pinyin_engine_candidate(engine, 0)));
	assert(gui_pinyin_engine_move_selection(engine, -1));
	assert(gui_pinyin_engine_page_index(engine) == 0);
	assert(gui_pinyin_engine_selected(engine) ==
		gui_pinyin_engine_candidate(engine, GUI_PINYIN_PAGE_SIZE - 1));
	assert(gui_pinyin_engine_page(engine, 1));
	assert(gui_pinyin_engine_page(engine, 1));
	assert(gui_pinyin_engine_page_index(engine) == GUI_PINYIN_PAGE_SIZE * 2);
	assert(gui_pinyin_engine_visible_count(engine) == GUI_PINYIN_CANDIDATE_MAX -
		GUI_PINYIN_PAGE_SIZE * 2);
	assert(!gui_pinyin_engine_page(engine, 1));
	gui_pinyin_engine_reset(engine);
}

static void test_editing(gui_pinyin_engine *engine)
{
	assert(!gui_pinyin_engine_append(engine, '\''));
	assert(!gui_pinyin_engine_append(engine, 'A'));
	assert(gui_pinyin_engine_append(engine, 'q'));
	assert(!strcmp(gui_pinyin_engine_input(engine), "q"));
	assert(gui_pinyin_engine_backspace(engine));
	assert(gui_pinyin_engine_input(engine)[0] == '\0');
	assert(!gui_pinyin_engine_backspace(engine));
	assert(gui_pinyin_engine_append(engine, 'x'));
	assert(gui_pinyin_engine_append(engine, 'i'));
	assert(gui_pinyin_engine_append(engine, '\''));
	assert(!strcmp(gui_pinyin_engine_input(engine), "xi'"));
	assert(!gui_pinyin_engine_append(engine, '\''));
	assert(gui_pinyin_engine_append(engine, 'a'));
	assert(gui_pinyin_engine_append(engine, 'n'));
	assert(!strcmp(gui_pinyin_engine_candidate(engine, 0), "西安"));
	gui_pinyin_engine_reset(engine);
	type(engine, "qzx");
	assert(!strcmp(gui_pinyin_engine_input(engine), "qzx"));
	gui_pinyin_engine_reset(engine);
	assert(gui_pinyin_engine_input(engine)[0] == '\0');
	assert(gui_pinyin_engine_candidate_count(engine) == 0);
	for (size_t index = 0; index < GUI_PINYIN_INPUT_MAX; index++)
		assert(gui_pinyin_engine_append(engine, 'a'));
	assert(strlen(gui_pinyin_engine_input(engine)) == GUI_PINYIN_INPUT_MAX);
	assert(!gui_pinyin_engine_append(engine, 'a'));
	gui_pinyin_engine_reset(engine);
}

int main(int argc, char **argv)
{
	const char *dictionary_path = argc == 2 ? argv[1] : GUI_PINYIN_DEFAULT_DICTIONARY;
	gui_pinyin_engine *engine;
	struct stat dictionary_stat;
	struct timespec started;
	struct timespec finished;
	uint64_t initialization_us;

	assert(argc <= 2);
#ifndef GUI_PINYIN_USE_RIME
	assert(gui_pinyin_engine_memory_bytes() <= 256U * 1024U);
#endif
	assert(stat(dictionary_path, &dictionary_stat) == 0);
	assert(clock_gettime(CLOCK_MONOTONIC, &started) == 0);
	engine = gui_pinyin_engine_create(dictionary_path);
	assert(clock_gettime(CLOCK_MONOTONIC, &finished) == 0);
	assert(engine != NULL);
	initialization_us = (uint64_t)(finished.tv_sec - started.tv_sec) * 1000000U +
		(finished.tv_nsec >= started.tv_nsec ?
		 (uint64_t)(finished.tv_nsec - started.tv_nsec) / 1000U :
		 1000000U - (uint64_t)(started.tv_nsec - finished.tv_nsec) / 1000U);
	printf("gui-pinyin: data=%lld bytes engine=%zu bytes init=%llu us\n",
		(long long)dictionary_stat.st_size, gui_pinyin_engine_memory_bytes(),
		(unsigned long long)initialization_us);
	test_candidates(engine);
	test_paging(engine);
	test_editing(engine);
	gui_pinyin_engine_destroy(engine);
	puts("gui-pinyin: candidate, paging and editing API passes");
	return 0;
}
