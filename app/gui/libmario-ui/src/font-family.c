#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <gui/font.h>

#define GUI_FONT_SCAN_PATH_MAX 1024

typedef struct {
	const char *family;
	int bold;
	int score;
	char path[GUI_FONT_SCAN_PATH_MAX];
} gui_font_search;

static int gui_font_file_name(const char *name)
{
	const char *extension = strrchr(name, '.');

	return extension != NULL &&
		(!strcasecmp(extension, ".ttf") || !strcasecmp(extension, ".otf") ||
		 !strcasecmp(extension, ".ttc"));
}

static void gui_font_scan_directory(FT_Library library, const char *directory_path,
				    unsigned int depth, gui_font_search *search)
{
	DIR *directory = opendir(directory_path);
	struct dirent *entry;

	if (directory == NULL)
		return;
	while (search->score != 0 && (entry = readdir(directory)) != NULL) {
		char candidate[GUI_FONT_SCAN_PATH_MAX];
		struct stat status;
		int length;

		if (entry->d_name[0] == '.' &&
		    (entry->d_name[1] == '\0' ||
		     (entry->d_name[1] == '.' && entry->d_name[2] == '\0')))
			continue;
		length = snprintf(candidate, sizeof(candidate), "%s/%s", directory_path,
				  entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(candidate))
			continue;
		if (gui_font_file_name(entry->d_name)) {
			FT_Face face = NULL;

			if (!FT_New_Face(library, candidate, 0, &face)) {
				if (face->family_name != NULL &&
				    !strcmp(face->family_name, search->family)) {
					int is_bold = (face->style_flags & FT_STYLE_FLAG_BOLD) != 0;
					int score = is_bold == search->bold ? 0 : 1;

					if (score < search->score) {
						search->score = score;
						memcpy(search->path, candidate, (size_t)length + 1);
					}
				}
				FT_Done_Face(face);
			}
			continue;
		}
		if (depth == 0 || stat(candidate, &status) < 0 ||
		    !S_ISDIR(status.st_mode))
			continue;
		gui_font_scan_directory(library, candidate, depth - 1, search);
	}
	closedir(directory);
}

static int gui_font_add_search_path(char paths[][GUI_FONT_SCAN_PATH_MAX],
				    size_t *count, const char *base,
				    const char *suffix)
{
	int length;

	if (base == NULL || *base != '/' || *count >= 5)
		return 0;
	length = snprintf(paths[*count], GUI_FONT_SCAN_PATH_MAX, "%s%s", base, suffix);
	if (length < 0 || length >= GUI_FONT_SCAN_PATH_MAX)
		return 0;
	(*count)++;
	return 1;
}

static int gui_font_find_family(const char *family, int bold, char *path,
				size_t path_size)
{
	static const char *const system_paths[] = {
		"/usr/share/fonts",
		"/usr/local/share/fonts",
	};
	FT_Library library;
	gui_font_search search = {
		.family = family,
		.bold = bold,
		.score = 2,
	};
	char user_paths[5][GUI_FONT_SCAN_PATH_MAX];
	const char *home = getenv("HOME");
	const char *xdg_data_home = getenv("XDG_DATA_HOME");
	size_t user_path_count = 0;

	if (FT_Init_FreeType(&library))
		return 0;
	if (xdg_data_home != NULL && *xdg_data_home == '/')
		gui_font_add_search_path(user_paths, &user_path_count, xdg_data_home,
					 "/fonts");
	gui_font_add_search_path(user_paths, &user_path_count, home,
				 "/.local/share/fonts");
	gui_font_add_search_path(user_paths, &user_path_count, home, "/.fonts");
	for (size_t index = 0; index < user_path_count && search.score != 0; index++)
		gui_font_scan_directory(library, user_paths[index], 6, &search);
	for (size_t index = 0; index < sizeof(system_paths) / sizeof(system_paths[0]) &&
	     search.score != 0; index++)
		gui_font_scan_directory(library, system_paths[index], 6, &search);
	FT_Done_FreeType(library);
	if (search.score == 2 || strlen(search.path) >= path_size)
		return 0;
	strcpy(path, search.path);
	return 1;
}

int gui_font_resolve_family(const char *family, char *path, size_t path_size)
{
	static const struct {
		const char *requested;
		const char *family;
		int bold;
	} aliases[] = {
		{ "DejaVu Sans Bold", "DejaVu Sans", 1 },
		{ "DejaVu Sans Mono Bold", "DejaVu Sans Mono", 1 },
		{ "DejaVu Sans Mono Nerd", "DejaVuSansM Nerd Font Mono", 0 },
	};
	const char *search_family = family;
	int bold = 0;

	if (family == NULL || path == NULL || path_size == 0)
		return 0;
	for (size_t index = 0; index < sizeof(aliases) / sizeof(aliases[0]); index++) {
		if (strcmp(family, aliases[index].requested))
			continue;
		search_family = aliases[index].family;
		bold = aliases[index].bold;
		break;
	}
	return gui_font_find_family(search_family, bold, path, path_size);
}

int gui_font_resolve_family_or_fallback(const char *family,
					const char *fallback_path, char *path,
					size_t path_size)
{
	struct stat status;
	size_t fallback_size;

	if (family == NULL || fallback_path == NULL || *fallback_path != '/' ||
	    path == NULL || path_size == 0)
		return 0;
	if (gui_font_resolve_family(family, path, path_size))
		return 1;
	fallback_size = strlen(fallback_path) + 1;
	if (fallback_size > path_size || stat(fallback_path, &status) < 0 ||
	    !S_ISREG(status.st_mode))
		return 0;
	memcpy(path, fallback_path, fallback_size);
	return 1;
}
