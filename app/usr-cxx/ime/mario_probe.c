#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gui/pinyin.h>

int main(int argc, char **argv)
{
	char input[GUI_PINYIN_INPUT_MAX + 2];
	gui_pinyin_engine *engine;

	if (argc != 2)
		return 2;
	engine = gui_pinyin_engine_create(argv[1]);
	if (engine == NULL)
		return 1;
	while (fgets(input, sizeof(input), stdin) != NULL) {
		size_t length = strcspn(input, "\r\n");
		size_t count;

		input[length] = '\0';
		gui_pinyin_engine_reset(engine);
		for (size_t index = 0; index < length; index++)
			gui_pinyin_engine_append(engine, input[index]);
		count = gui_pinyin_engine_visible_count(engine);
		if (count > 5)
			count = 5;
		printf("%s", input);
		for (size_t index = 0; index < count; index++)
			printf("\t%s", gui_pinyin_engine_candidate(engine, index));
		putchar('\n');
	}
	gui_pinyin_engine_destroy(engine);
	return 0;
}
