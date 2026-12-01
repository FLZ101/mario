#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <gui/pinyin.h>
#include <gui/protocol.h>

#include "rime_api.h"

#define GUI_PINYIN_RIME_USER_DIR_MAX 512U
#define GUI_PINYIN_RIME_BUILD_DIR "build"

struct gui_pinyin_engine {
	RimeSessionId session;
	char input[GUI_PINYIN_INPUT_MAX + 1];
	char candidates[GUI_PINYIN_CANDIDATE_MAX][GUI_PINYIN_TEXT_MAX_BYTES];
	size_t candidate_count;
	size_t page_index;
	size_t selected_index;
};

static RimeApi *gui_pinyin_rime_api;
static size_t gui_pinyin_rime_users;
static char gui_pinyin_rime_shared_dir[GUI_PINYIN_RIME_USER_DIR_MAX];
static char gui_pinyin_rime_user_dir[GUI_PINYIN_RIME_USER_DIR_MAX];

static int gui_pinyin_directory_exists(const char *path)
{
	struct stat status;

	return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

static int gui_pinyin_rime_file_exists(const char *directory,
				       const char *name)
{
	char path[GUI_PINYIN_RIME_USER_DIR_MAX];
	struct stat status;
	int path_bytes = snprintf(path, sizeof(path), "%s/%s", directory, name);

	return path_bytes >= 0 && (size_t)path_bytes < sizeof(path) &&
		stat(path, &status) == 0 && S_ISREG(status.st_mode) &&
		status.st_size > 0;
}

static int gui_pinyin_rime_data_ready(const char *user_data_dir)
{
	char build_dir[GUI_PINYIN_RIME_USER_DIR_MAX];
	int path_bytes = snprintf(build_dir, sizeof(build_dir), "%s/%s",
				  user_data_dir, GUI_PINYIN_RIME_BUILD_DIR);

	return path_bytes >= 0 && (size_t)path_bytes < sizeof(build_dir) &&
		gui_pinyin_rime_file_exists(build_dir,
					    "pinyin_simp.schema.yaml") &&
		gui_pinyin_rime_file_exists(build_dir, "pinyin_simp.prism.bin") &&
		gui_pinyin_rime_file_exists(build_dir, "pinyin_simp.table.bin");
}

static int gui_pinyin_rime_shared_data_ready(const char *shared_data_dir)
{
	static const char *const required_files[] = {
		"default.yaml",
		"pinyin_simp.schema.yaml",
		"pinyin_simp.dict.yaml",
		"key_bindings.yaml",
		"punctuation.yaml",
		"symbols.yaml",
	};

	for (size_t index = 0;
	     index < sizeof(required_files) / sizeof(required_files[0]); index++) {
		if (!gui_pinyin_rime_file_exists(shared_data_dir,
						required_files[index]))
			return 0;
	}
	return 1;
}

static int gui_pinyin_mkdir_tree(const char *path)
{
	char copy[GUI_PINYIN_RIME_USER_DIR_MAX];
	size_t bytes;

	if (path == NULL || path[0] != '/')
		return 0;
	bytes = strlen(path);
	if (bytes == 0 || bytes >= sizeof(copy))
		return 0;
	memcpy(copy, path, bytes + 1);
	for (char *cursor = copy + 1; *cursor != '\0'; cursor++) {
		if (*cursor != '/')
			continue;
		*cursor = '\0';
		if (mkdir(copy, 0755) != 0 && errno != EEXIST)
			return 0;
		*cursor = '/';
	}
	if (mkdir(copy, 0755) != 0 && errno != EEXIST)
		return 0;
	return gui_pinyin_directory_exists(copy);
}

static int gui_pinyin_rime_runtime_acquire(const char *shared_dir,
					  const char *user_dir)
{
	RimeTraits traits = { 0 };
	char schema_file[GUI_PINYIN_RIME_USER_DIR_MAX];
	size_t shared_bytes = strlen(shared_dir);
	size_t user_bytes = strlen(user_dir);
	int needs_deployment;
	int schema_file_bytes = -1;

	if (shared_bytes >= sizeof(gui_pinyin_rime_shared_dir) ||
	    user_bytes >= sizeof(gui_pinyin_rime_user_dir))
		return 0;
	if (gui_pinyin_rime_users != 0) {
		if (strcmp(shared_dir, gui_pinyin_rime_shared_dir) != 0 ||
		    strcmp(user_dir, gui_pinyin_rime_user_dir) != 0)
			return 0;
		gui_pinyin_rime_users++;
		return 1;
	}
	needs_deployment = !gui_pinyin_rime_data_ready(user_dir);
	if (needs_deployment) {
		schema_file_bytes = snprintf(schema_file, sizeof(schema_file),
					     "%s/pinyin_simp.schema.yaml", shared_dir);
		if (!gui_pinyin_rime_shared_data_ready(shared_dir) ||
		    schema_file_bytes < 0 ||
		    (size_t)schema_file_bytes >= sizeof(schema_file)) {
			fprintf(stderr, "gui-pinyin: Rime source data is incomplete\n");
			return 0;
		}
	}
	gui_pinyin_rime_api = rime_get_api();
	if (gui_pinyin_rime_api == NULL ||
	    (needs_deployment &&
	     (gui_pinyin_rime_api->deployer_initialize == NULL ||
	      gui_pinyin_rime_api->deploy_schema == NULL))) {
		gui_pinyin_rime_api = NULL;
		return 0;
	}
	memcpy(gui_pinyin_rime_shared_dir, shared_dir, shared_bytes + 1);
	memcpy(gui_pinyin_rime_user_dir, user_dir, user_bytes + 1);
	RIME_STRUCT_INIT(RimeTraits, traits);
	traits.shared_data_dir = gui_pinyin_rime_shared_dir;
	traits.user_data_dir = gui_pinyin_rime_user_dir;
	traits.log_dir = gui_pinyin_rime_user_dir;
	traits.distribution_name = "Mario";
	traits.distribution_code_name = "mario";
	traits.distribution_version = "1";
	traits.app_name = "mario-ime";
	gui_pinyin_rime_api->setup(&traits);
	gui_pinyin_rime_api->initialize(&traits);
	if (needs_deployment) {
		gui_pinyin_rime_api->deployer_initialize(&traits);
		if (!gui_pinyin_rime_api->deploy_schema(schema_file) ||
		    !gui_pinyin_rime_data_ready(user_dir)) {
			fprintf(stderr, "gui-pinyin: cannot deploy the Simplified Pinyin data\n");
			gui_pinyin_rime_api->finalize();
			gui_pinyin_rime_api = NULL;
			gui_pinyin_rime_shared_dir[0] = '\0';
			gui_pinyin_rime_user_dir[0] = '\0';
			return 0;
		}
	}
	gui_pinyin_rime_users = 1;
	return 1;
}

static void gui_pinyin_rime_runtime_release(void)
{
	if (gui_pinyin_rime_users == 0)
		return;
	gui_pinyin_rime_users--;
	if (gui_pinyin_rime_users != 0)
		return;
	gui_pinyin_rime_api->finalize();
	gui_pinyin_rime_api = NULL;
	gui_pinyin_rime_shared_dir[0] = '\0';
	gui_pinyin_rime_user_dir[0] = '\0';
}

static void gui_pinyin_rime_refresh(gui_pinyin_engine *engine)
{
	RimeCandidateListIterator iterator = { 0 };
	const char *input = gui_pinyin_rime_api->get_input(engine->session);

	engine->input[0] = '\0';
	engine->candidate_count = 0;
	if (input != NULL) {
		size_t input_bytes = strlen(input);
		if (input_bytes <= GUI_PINYIN_INPUT_MAX)
			memcpy(engine->input, input, input_bytes + 1);
	}
	if (!gui_pinyin_rime_api->candidate_list_begin(engine->session, &iterator))
		return;
	while (engine->candidate_count < GUI_PINYIN_CANDIDATE_MAX &&
	       gui_pinyin_rime_api->candidate_list_next(&iterator)) {
		const char *text = iterator.candidate.text;
		size_t text_bytes;

		if (text == NULL)
			continue;
		text_bytes = strlen(text);
		if (text_bytes == 0 || text_bytes >= GUI_PINYIN_TEXT_MAX_BYTES ||
		    !gui_protocol_text_valid(text, text_bytes)) {
			engine->candidate_count = 0;
			break;
		}
		memcpy(engine->candidates[engine->candidate_count], text, text_bytes + 1);
		engine->candidate_count++;
	}
	gui_pinyin_rime_api->candidate_list_end(&iterator);
}

static size_t gui_pinyin_visible_count(const gui_pinyin_engine *engine)
{
	size_t remaining;

	if (engine == NULL || engine->page_index >= engine->candidate_count)
		return 0;
	remaining = engine->candidate_count - engine->page_index;
	return remaining < GUI_PINYIN_PAGE_SIZE ? remaining : GUI_PINYIN_PAGE_SIZE;
}

static void gui_pinyin_rime_select_index(gui_pinyin_engine *engine)
{
	if (engine->candidate_count == 0)
		return;
	(void)gui_pinyin_rime_api->select_candidate(engine->session,
							  engine->selected_index);
}

gui_pinyin_engine *gui_pinyin_engine_create(const char *shared_data_dir)
{
	const char *home = getenv("HOME");
	const char *data_dir = shared_data_dir != NULL ? shared_data_dir :
		GUI_PINYIN_DEFAULT_RIME_DATA;
	char user_data_dir[GUI_PINYIN_RIME_USER_DIR_MAX];
	int user_data_dir_bytes;
	gui_pinyin_engine *engine;

	if (!gui_pinyin_directory_exists(data_dir)) {
		fprintf(stderr, "gui-pinyin: Rime shared data is unavailable: %s\n",
			data_dir);
		return NULL;
	}
	if (home == NULL)
		user_data_dir_bytes = -1;
	else
		user_data_dir_bytes = snprintf(user_data_dir, sizeof(user_data_dir),
					       "%s/.config/mario/rime", home);
	if (user_data_dir_bytes < 0 ||
	    (size_t)user_data_dir_bytes >= sizeof(user_data_dir) ||
	    !gui_pinyin_mkdir_tree(user_data_dir)) {
		fprintf(stderr, "gui-pinyin: cannot prepare Rime user data directory\n");
		return NULL;
	}
	if (!gui_pinyin_rime_runtime_acquire(data_dir, user_data_dir)) {
		fprintf(stderr, "gui-pinyin: cannot initialize Rime runtime\n");
		return NULL;
	}
	engine = calloc(1, sizeof(*engine));
	if (engine == NULL)
		goto fail_runtime;
	engine->session = gui_pinyin_rime_api->create_session();
	if (engine->session == 0 ||
	    !gui_pinyin_rime_api->select_schema(engine->session, "pinyin_simp")) {
		fprintf(stderr, "gui-pinyin: cannot select the Simplified Pinyin schema\n");
		if (engine->session != 0)
			gui_pinyin_rime_api->destroy_session(engine->session);
		free(engine);
		goto fail_runtime;
	}
	return engine;

fail_runtime:
	gui_pinyin_rime_runtime_release();
	return NULL;
}

void gui_pinyin_engine_destroy(gui_pinyin_engine *engine)
{
	if (engine == NULL)
		return;
	gui_pinyin_rime_api->destroy_session(engine->session);
	free(engine);
	gui_pinyin_rime_runtime_release();
}

size_t gui_pinyin_engine_memory_bytes(void)
{
	return sizeof(gui_pinyin_engine);
}

int gui_pinyin_engine_append(gui_pinyin_engine *engine, char input)
{
	if (engine == NULL ||
	    !((input >= 'a' && input <= 'z') || input == '\'') ||
	    strlen(engine->input) == GUI_PINYIN_INPUT_MAX ||
	    (input == '\'' && (engine->input[0] == '\0' ||
	     engine->input[strlen(engine->input) - 1] == '\'')))
		return 0;
	if (!gui_pinyin_rime_api->process_key(engine->session,
					       (unsigned char)input, 0))
		return 0;
	engine->page_index = 0;
	engine->selected_index = 0;
	gui_pinyin_rime_refresh(engine);
	return 1;
}

int gui_pinyin_engine_backspace(gui_pinyin_engine *engine)
{
	if (engine == NULL || engine->input[0] == '\0' ||
	    !gui_pinyin_rime_api->process_key(engine->session, 0xff08, 0))
		return 0;
	engine->page_index = 0;
	engine->selected_index = 0;
	gui_pinyin_rime_refresh(engine);
	return 1;
}

void gui_pinyin_engine_reset(gui_pinyin_engine *engine)
{
	if (engine == NULL)
		return;
	gui_pinyin_rime_api->clear_composition(engine->session);
	engine->input[0] = '\0';
	engine->candidate_count = 0;
	engine->page_index = 0;
	engine->selected_index = 0;
}

const char *gui_pinyin_engine_input(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->input : "";
}

size_t gui_pinyin_engine_candidate_count(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->candidate_count : 0;
}

size_t gui_pinyin_engine_page_index(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->page_index : 0;
}

size_t gui_pinyin_engine_page_count(const gui_pinyin_engine *engine)
{
	return engine == NULL || engine->candidate_count == 0 ? 0 :
		(engine->candidate_count + GUI_PINYIN_PAGE_SIZE - 1) /
		GUI_PINYIN_PAGE_SIZE;
}

size_t gui_pinyin_engine_visible_count(const gui_pinyin_engine *engine)
{
	return gui_pinyin_visible_count(engine);
}

const char *gui_pinyin_engine_candidate(const gui_pinyin_engine *engine,
				       size_t visible_index)
{
	size_t index;

	if (engine == NULL || visible_index >= gui_pinyin_visible_count(engine))
		return NULL;
	index = engine->page_index + visible_index;
	return engine->candidates[index];
}

int gui_pinyin_engine_select(gui_pinyin_engine *engine, size_t visible_index)
{
	if (engine == NULL || visible_index >= gui_pinyin_visible_count(engine))
		return 0;
	engine->selected_index = engine->page_index + visible_index;
	gui_pinyin_rime_select_index(engine);
	return 1;
}

int gui_pinyin_engine_move_selection(gui_pinyin_engine *engine, int direction)
{
	if (engine == NULL || direction == 0 || engine->candidate_count == 0)
		return 0;
	if (direction < 0 && engine->selected_index != 0)
		engine->selected_index--;
	else if (direction > 0 && engine->selected_index + 1 < engine->candidate_count)
		engine->selected_index++;
	engine->page_index = engine->selected_index / GUI_PINYIN_PAGE_SIZE *
		GUI_PINYIN_PAGE_SIZE;
	gui_pinyin_rime_select_index(engine);
	return 1;
}

int gui_pinyin_engine_page(gui_pinyin_engine *engine, int direction)
{
	if (engine == NULL || direction == 0)
		return 0;
	if (direction < 0 && engine->page_index != 0)
		engine->page_index -= GUI_PINYIN_PAGE_SIZE;
	else if (direction > 0 && engine->page_index + GUI_PINYIN_PAGE_SIZE <
		 engine->candidate_count)
		engine->page_index += GUI_PINYIN_PAGE_SIZE;
	else
		return 0;
	engine->selected_index = engine->page_index;
	gui_pinyin_rime_select_index(engine);
	return 1;
}

const char *gui_pinyin_engine_selected(const gui_pinyin_engine *engine)
{
	return engine != NULL && engine->selected_index < engine->candidate_count ?
		engine->candidates[engine->selected_index] : NULL;
}
