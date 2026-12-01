#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rime_api.h"

static uint64_t probe_started_us;
static uint64_t initialization_us;
static uint64_t schema_selection_us;
static uint64_t total_key_us;
static uint64_t max_key_us;
static unsigned int key_count;
static unsigned int max_sampled_rss_kb;

static uint64_t monotonic_usec(void)
{
	struct timespec now;

	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0 || now.tv_sec < 0)
		return 0;
	return (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
}

static void sample_rss(void)
{
	char line[128];
	unsigned int resident_kb;
	FILE *status = fopen("/proc/self/status", "r");

	if (status == NULL)
		return;
	while (fgets(line, sizeof(line), status) != NULL) {
		if (strncmp(line, "VmRSS:", 6) == 0 &&
		    sscanf(line + 6, "%u", &resident_kb) == 1 &&
		    resident_kb > max_sampled_rss_kb)
			max_sampled_rss_kb = resident_kb;
	}
	fclose(status);
}

static int process_key(RimeApi *api, RimeSessionId session, int keycode)
{
	uint64_t started = monotonic_usec();
	int result = api->process_key(session, keycode, 0);
	uint64_t finished = monotonic_usec();
	uint64_t elapsed = finished >= started ? finished - started : 0;

	total_key_us += elapsed;
	if (elapsed > max_key_us)
		max_key_us = elapsed;
	key_count++;
	sample_rss();
	return result;
}

static int feed(RimeApi *api, RimeSessionId session, const char *input)
{
	for (size_t index = 0; input[index] != '\0'; index++) {
		if (!process_key(api, session, (unsigned char)input[index]))
			return 0;
	}
	return 1;
}

static void trace_stage(const char *stage)
{
	if (getenv("RIME_PROBE_DEBUG") != NULL)
		fprintf(stderr, "RIME_PROBE: %s\n", stage);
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
	if (!feed(api, session, "nihao") || !api->get_context(session, &context)) {
		trace_stage("selftest nihao context failed");
		goto out;
	}
	context_loaded = 1;
	if (context.menu.num_candidates == 0 ||
	    strcmp(context.menu.candidates[0].text, "你好") != 0) {
		fprintf(stderr, "RIME_PROBE: nihao candidates=%d first=%s\n",
			context.menu.num_candidates,
			context.menu.num_candidates > 0 ? context.menu.candidates[0].text : "<none>");
		goto out;
	}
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
	if (!process_key(api, session, 0xff08))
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
	int skip_maintenance = getenv("RIME_PROBE_SKIP_MAINTENANCE") != NULL;
	RimeTraits traits = { 0 };
	RimeApi *api;
	RimeSessionId session;
	char input[128];
	int run_selftest = argc == 2 && strcmp(argv[1], "--selftest") == 0;

	probe_started_us = monotonic_usec();
	trace_stage("get_api: begin");
	api = rime_get_api();
	trace_stage("get_api: done");
	if ((!run_selftest && argc != 1) || shared_data_dir == NULL ||
	    user_data_dir == NULL || api == NULL)
		return 2;
	RIME_STRUCT_INIT(RimeTraits, traits);
	traits.shared_data_dir = shared_data_dir;
	traits.user_data_dir = user_data_dir;
	traits.log_dir = "";
	traits.app_name = "rime.mario.pinyin_benchmark";
	trace_stage("setup: begin");
	uint64_t initialization_started_us = monotonic_usec();
	api->setup(&traits);
	trace_stage("setup: done");
	trace_stage("initialize: begin");
	api->initialize(&traits);
	uint64_t initialized_us = monotonic_usec();
	initialization_us = initialized_us >= initialization_started_us ?
		initialized_us - initialization_started_us : 0;
	sample_rss();
	trace_stage("initialize: done");
	if (!skip_maintenance) {
		trace_stage("maintenance: begin");
		if (!api->start_maintenance(False)) {
			fprintf(stderr, "Rime maintenance failed\n");
			api->finalize();
			return 1;
		}
		trace_stage("maintenance: started");
		api->join_maintenance_thread();
		trace_stage("maintenance: joined");
	} else {
		trace_stage("maintenance: skipped");
	}
	uint64_t schema_started_us = monotonic_usec();
	session = api->create_session();
	trace_stage("session: created");
	if (!session || !api->select_schema(session, "pinyin_simp")) {
		fprintf(stderr, "Rime failed to create a Pinyin session\n");
		api->finalize();
		return 1;
	}
	uint64_t schema_selected_us = monotonic_usec();
	schema_selection_us = schema_selected_us >= schema_started_us ?
		schema_selected_us - schema_started_us : 0;
	sample_rss();
	trace_stage("schema: selected");
	if (run_selftest) {
		trace_stage("selftest: begin");
		if (!selftest(api, session)) {
			fprintf(stderr, "Rime Pinyin API self-test failed\n");
			api->destroy_session(session);
			api->finalize();
			return 1;
		}
		puts("RIME_SELFTEST_OK");
		sample_rss();
		uint64_t startup_us = schema_selected_us >= probe_started_us ?
			schema_selected_us - probe_started_us : 0;
		printf("RIME_METRICS startup_us=%llu init_us=%llu schema_us=%llu "
		       "key_avg_us=%llu key_max_us=%llu rss_peak_sampled_kb=%u\n",
		       (unsigned long long)startup_us,
		       (unsigned long long)initialization_us,
		       (unsigned long long)schema_selection_us,
		       (unsigned long long)(key_count == 0 ? 0 : total_key_us / key_count),
		       (unsigned long long)max_key_us,
		       max_sampled_rss_kb);
		trace_stage("selftest: done");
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
