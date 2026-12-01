#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rime_api.h"

static int feed(RimeApi *api, RimeSessionId session, const char *input)
{
	for (size_t index = 0; input[index] != '\0'; index++) {
		if (!api->process_key(session, (unsigned char)input[index], 0))
			return 0;
	}
	return 1;
}

static int selftest(RimeApi *api, RimeSessionId session)
{
	RimeContext context = { 0 };
	RimeCommit commit = { 0 };
	const char *input;
	int context_loaded = 0;
	int commit_loaded = 0;
	int result = 0;

	RIME_STRUCT_INIT(RimeContext, context);
	if (!feed(api, session, "nihao") || !api->get_context(session, &context))
		goto out;
	context_loaded = 1;
	if (context.menu.num_candidates == 0 ||
	    strcmp(context.menu.candidates[0].text, "你好") != 0)
		goto out;
	api->free_context(&context);
	context_loaded = 0;
	memset(&context, 0, sizeof(context));
	RIME_STRUCT_INIT(RimeContext, context);
	api->clear_composition(session);
	if (!feed(api, session, "xi'an") || !api->get_context(session, &context))
		goto out;
	context_loaded = 1;
	if (context.menu.num_candidates == 0 ||
	    strcmp(context.menu.candidates[0].text, "西安") != 0)
		goto out;
	api->free_context(&context);
	context_loaded = 0;
	memset(&context, 0, sizeof(context));
	RIME_STRUCT_INIT(RimeContext, context);
	api->clear_composition(session);
	if (!feed(api, session, "shi") || !api->get_context(session, &context))
		goto out;
	context_loaded = 1;
	if (context.menu.num_candidates == 0 || !api->change_page(session, False))
		goto out;
	api->free_context(&context);
	context_loaded = 0;
	memset(&context, 0, sizeof(context));
	RIME_STRUCT_INIT(RimeContext, context);
	if (!api->get_context(session, &context))
		goto out;
	context_loaded = 1;
	if (context.menu.page_no == 0)
		goto out;
	api->free_context(&context);
	context_loaded = 0;
	memset(&context, 0, sizeof(context));
	RIME_STRUCT_INIT(RimeContext, context);
	api->clear_composition(session);
	if (!feed(api, session, "nihao"))
		goto out;
	if (!api->process_key(session, 0xff08, 0))
		goto out;
	input = api->get_input(session);
	if (input == NULL || strcmp(input, "niha") != 0)
		goto out;
	api->clear_composition(session);
	if (!feed(api, session, "nihao") ||
	    !api->select_candidate_on_current_page(session, 0) ||
	    !api->commit_composition(session))
		goto out;
	RIME_STRUCT_INIT(RimeCommit, commit);
	if (!api->get_commit(session, &commit))
		goto out;
	commit_loaded = 1;
	if (commit.text == NULL || strcmp(commit.text, "你好") != 0)
		goto out;
	api->free_commit(&commit);
	commit_loaded = 0;
	api->clear_composition(session);
	input = api->get_input(session);
	if (input == NULL || input[0] != '\0')
		goto out;
	result = 1;
out:
	if (context_loaded)
		api->free_context(&context);
	if (commit_loaded)
		api->free_commit(&commit);
	return result;
}

int main(int argc, char **argv)
{
	const char *shared_data_dir = getenv("RIME_SHARED_DIR");
	const char *user_data_dir = getenv("RIME_USER_DIR");
	RimeTraits traits = { 0 };
	RimeApi *api = rime_get_api();
	RimeSessionId session;
	char input[128];
	int run_selftest = argc == 2 && strcmp(argv[1], "--selftest") == 0;

	if ((!run_selftest && argc != 1) || shared_data_dir == NULL ||
	    user_data_dir == NULL || api == NULL)
		return 2;
	RIME_STRUCT_INIT(RimeTraits, traits);
	traits.shared_data_dir = shared_data_dir;
	traits.user_data_dir = user_data_dir;
	traits.log_dir = "";
	traits.app_name = "rime.mario.pinyin_benchmark";
	api->setup(&traits);
	api->initialize(&traits);
	if (!api->start_maintenance(False)) {
		fprintf(stderr, "Rime maintenance failed\n");
		api->finalize();
		return 1;
	}
	api->join_maintenance_thread();
	session = api->create_session();
	if (!session || !api->select_schema(session, "pinyin_simp")) {
		fprintf(stderr, "Rime failed to create a Pinyin session\n");
		api->finalize();
		return 1;
	}
	if (run_selftest) {
		if (!selftest(api, session)) {
			fprintf(stderr, "Rime Pinyin API self-test failed\n");
			api->destroy_session(session);
			api->finalize();
			return 1;
		}
		puts("RIME_SELFTEST_OK");
	} else {
		while (fgets(input, sizeof(input), stdin) != NULL) {
			RimeContext context = { 0 };
			size_t length = strcspn(input, "\r\n");

			input[length] = '\0';
			api->clear_composition(session);
			if (!feed(api, session, input)) {
				fprintf(stderr, "Rime declined a Pinyin key\n");
				api->destroy_session(session);
				api->finalize();
				return 1;
			}
			RIME_STRUCT_INIT(RimeContext, context);
			printf("%s", input);
			if (api->get_context(session, &context)) {
				for (int index = 0; index < context.menu.num_candidates; index++)
					printf("\t%s", context.menu.candidates[index].text);
				api->free_context(&context);
			}
			putchar('\n');
		}
	}
	api->destroy_session(session);
	api->finalize();
	return 0;
}
