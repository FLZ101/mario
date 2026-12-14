#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <app/gui-session.h>
#include <gui/protocol.h>

#define WM_QUERY_DEFAULT_TIMEOUT_MS 2000
#define WM_QUERY_JSON_LIMIT (GUI_PROTOCOL_OUTPUT_LIMIT * 6U + 1024U)
#define WM_QUERY_MIN_WINDOW_FRAME (GUI_PROTOCOL_HEADER_SIZE + \
	 sizeof(gui_protocol_wire_query_window))
#define WM_QUERY_MAX_WINDOWS (GUI_PROTOCOL_OUTPUT_LIMIT / WM_QUERY_MIN_WINDOW_FRAME)

static uint8_t frame[GUI_PROTOCOL_MAX_MESSAGE_SIZE];
static char json_output[WM_QUERY_JSON_LIMIT];
static uint32_t query_window_ids[WM_QUERY_MAX_WINDOWS];
static size_t json_output_bytes;
static struct timespec io_deadline;

typedef struct {
	gui_protocol_query_kind kind;
	uint16_t selector_flags;
	uint32_t window_id;
	const uint8_t *title;
	uint16_t title_bytes;
	int timeout_ms;
} query_options;

static uint16_t get_u16(const uint8_t *bytes)
{
	return (uint16_t)bytes[0] | (uint16_t)bytes[1] << 8;
}

static uint32_t get_u32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	       (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint64_t get_u64(const uint8_t *bytes)
{
	uint64_t value = 0;

	for (unsigned int index = 0; index < 8; index++)
		value |= (uint64_t)bytes[index] << (index * 8);
	return value;
}

static void put_u16(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

static void put_u32(uint8_t *bytes, uint32_t value)
{
	for (unsigned int index = 0; index < 4; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static int wait_for_fd(int fd, short events)
{
	for (;;) {
		struct timespec now;
		struct pollfd descriptor = { .fd = fd, .events = events };
		int64_t remaining_ms;
		int ready;

		if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
			return -1;
		remaining_ms = (int64_t)(io_deadline.tv_sec - now.tv_sec) * 1000 +
			(io_deadline.tv_nsec - now.tv_nsec) / 1000000;
		if (remaining_ms <= 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		ready = poll(&descriptor, 1,
			remaining_ms > INT_MAX ? INT_MAX : (int)remaining_ms);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0) {
			if (ready == 0)
				errno = ETIMEDOUT;
			return -1;
		}
		if (descriptor.revents & events)
			return 0;
		errno = EIO;
		return -1;
	}
}

static int connect_with_deadline(int fd, const struct sockaddr *address,
				 socklen_t address_bytes)
{
	struct pollfd descriptor = { .fd = fd, .events = POLLOUT };
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -1;
	if (connect(fd, address, address_bytes) == 0)
		return 0;
	if (errno != EINPROGRESS && errno != EAGAIN && errno != EINTR)
		return -1;
	for (;;) {
		struct timespec now;
		int64_t remaining_ms;
		int ready;

		if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
			return -1;
		remaining_ms = (int64_t)(io_deadline.tv_sec - now.tv_sec) * 1000 +
			(io_deadline.tv_nsec - now.tv_nsec) / 1000000;
		if (remaining_ms <= 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		descriptor.revents = 0;
		ready = poll(&descriptor, 1,
			remaining_ms > INT_MAX ? INT_MAX : (int)remaining_ms);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready == 0) {
			errno = ETIMEDOUT;
			return -1;
		}
		if (ready < 0)
			return -1;
		if (descriptor.revents & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)) {
			int status = 0;
			socklen_t status_bytes = sizeof(status);

			if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &status, &status_bytes) < 0)
				return -1;
			if (status != 0) {
				errno = status;
				return -1;
			}
			return 0;
		}
	}
}

static int write_full(int fd, const void *buffer, size_t byte_count)
{
	const uint8_t *bytes = buffer;

	while (byte_count != 0) {
		ssize_t count;

		if (wait_for_fd(fd, POLLOUT) < 0)
			return -1;
		count = write(fd, bytes, byte_count);
		if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (count <= 0)
			return -1;
		bytes += count;
		byte_count -= (size_t)count;
	}
	return 0;
}

static int read_full(int fd, void *buffer, size_t byte_count)
{
	uint8_t *bytes = buffer;

	while (byte_count != 0) {
		ssize_t count;

		if (wait_for_fd(fd, POLLIN) < 0)
			return -1;
		count = read(fd, bytes, byte_count);
		if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (count <= 0) {
			if (count == 0)
				errno = ECONNRESET;
			return -1;
		}
		bytes += count;
		byte_count -= (size_t)count;
	}
	return 0;
}

static int send_message(int fd, gui_protocol_type type, const void *payload,
			size_t payload_bytes)
{
	uint8_t header[GUI_PROTOCOL_HEADER_SIZE] = { 0 };
	uint32_t length;

	if (gui_protocol_message_length(payload_bytes, &length) < 0 ||
	    gui_protocol_encode_header(header, sizeof(header), type, payload_bytes) < 0)
		return -1;
	put_u32(header, length);
	if (write_full(fd, header, sizeof(header)) < 0)
		return -1;
	return payload_bytes == 0 ? 0 : write_full(fd, payload, payload_bytes);
}

static int read_message(int fd, gui_protocol_header *header, uint8_t **payload,
			size_t *payload_bytes)
{
	uint8_t wire_header[GUI_PROTOCOL_HEADER_SIZE];
	uint32_t length;
	uint16_t type;

	if (read_full(fd, wire_header, sizeof(wire_header)) < 0)
		return -1;
	length = get_u32(wire_header);
	type = get_u16(wire_header + 4);
	if (length < GUI_PROTOCOL_HEADER_SIZE || length > sizeof(frame) ||
	    get_u16(wire_header + 6) != 0 || type < GUI_PROTOCOL_HELLO ||
	    type > GUI_PROTOCOL_QUERY_END) {
		errno = EPROTO;
		return -1;
	}
	header->length = length;
	header->type = (gui_protocol_type)type;
	*payload_bytes = length - GUI_PROTOCOL_HEADER_SIZE;
	*payload = frame;
	return *payload_bytes == 0 ? 0 : read_full(fd, frame, *payload_bytes);
}

static int json_appendf(const char *format, ...)
{
	va_list arguments;
	int count;

	if (json_output_bytes >= sizeof(json_output)) {
		errno = EOVERFLOW;
		return -1;
	}
	va_start(arguments, format);
	count = vsnprintf(json_output + json_output_bytes,
		sizeof(json_output) - json_output_bytes, format, arguments);
	va_end(arguments);
	if (count < 0 || (size_t)count >= sizeof(json_output) - json_output_bytes) {
		errno = EOVERFLOW;
		return -1;
	}
	json_output_bytes += (size_t)count;
	return 0;
}

static int utf8_valid(const uint8_t *bytes, size_t byte_count)
{
	size_t offset = 0;

	while (offset < byte_count) {
		uint32_t codepoint;
		uint8_t first = bytes[offset++];
		unsigned int continuation_count;

		if (first < 0x80) {
			continue;
		} else if (first >= 0xc2 && first <= 0xdf) {
			codepoint = first & 0x1f;
			continuation_count = 1;
		} else if (first >= 0xe0 && first <= 0xef) {
			codepoint = first & 0x0f;
			continuation_count = 2;
		} else if (first >= 0xf0 && first <= 0xf4) {
			codepoint = first & 0x07;
			continuation_count = 3;
		} else {
			return 0;
		}
		if (continuation_count > byte_count - offset)
			return 0;
		for (unsigned int index = 0; index < continuation_count; index++) {
			uint8_t continuation = bytes[offset++];

			if ((continuation & 0xc0) != 0x80)
				return 0;
			codepoint = (codepoint << 6) | (continuation & 0x3f);
		}
		if ((continuation_count == 2 && codepoint < 0x800) ||
		    (continuation_count == 3 && codepoint < 0x10000) ||
		    (codepoint >= 0xd800 && codepoint <= 0xdfff) || codepoint > 0x10ffff)
			return 0;
	}
	return 1;
}

static int json_append_string(const uint8_t *bytes, size_t byte_count)
{
	int valid_utf8 = utf8_valid(bytes, byte_count);

	if (json_appendf("\"") < 0)
		return -1;
	for (size_t index = 0; index < byte_count; index++) {
		uint8_t byte = bytes[index];

		if (byte == '"' || byte == '\\') {
			if (json_appendf("\\%c", byte) < 0)
				return -1;
		} else if (byte < 0x20 || byte >= 0x7f) {
			if (byte >= 0x80 && valid_utf8) {
				if (json_output_bytes + 1 >= sizeof(json_output)) {
					errno = EOVERFLOW;
					return -1;
				}
				json_output[json_output_bytes++] = (char)byte;
			} else if (json_appendf("\\u%04x", byte) < 0) {
				return -1;
			}
		} else if (json_appendf("%c", byte) < 0) {
			return -1;
		}
	}
	return json_appendf("\"");
}

static const char *cursor_shape_name(uint32_t shape)
{
	static const char *const names[] = {
		"arrow", "resize-horizontal", "resize-vertical", "resize-nw-se",
		"resize-ne-sw", "move",
	};

	return shape < sizeof(names) / sizeof(names[0]) ? names[shape] : "unknown";
}

static int append_window(const uint8_t *payload, size_t payload_bytes, int first)
{
	uint16_t title_bytes;
	uint32_t flags;
	const uint32_t known_flags = GUI_PROTOCOL_QUERY_FOCUSED |
		GUI_PROTOCOL_QUERY_MINIMIZED | GUI_PROTOCOL_QUERY_MAXIMIZED |
		GUI_PROTOCOL_QUERY_FULLSCREEN | GUI_PROTOCOL_QUERY_MAPPED |
		GUI_PROTOCOL_QUERY_VISIBLE | GUI_PROTOCOL_QUERY_MODE_PENDING |
		GUI_PROTOCOL_QUERY_TRANSITION_PENDING;

	if (payload_bytes < sizeof(gui_protocol_wire_query_window))
		goto malformed;
	title_bytes = get_u16(payload + 32);
	flags = get_u32(payload + 28);
	if (get_u16(payload + 34) != 0 || title_bytes > GUI_PROTOCOL_MAX_TITLE_BYTES ||
	    payload_bytes != sizeof(gui_protocol_wire_query_window) + title_bytes ||
	    (flags & ~known_flags) != 0)
		goto malformed;
	if ((!first && json_appendf(",") < 0) ||
	    json_appendf("{\"id\":%u,\"title\":", get_u32(payload)) < 0 ||
	    json_append_string(payload + sizeof(gui_protocol_wire_query_window), title_bytes) < 0 ||
	    json_appendf(",\"x\":%d,\"y\":%d,\"width\":%u,\"height\":%u,\"stack\":%llu,"
		"\"focused\":%s,\"minimized\":%s,\"maximized\":%s,\"fullscreen\":%s,"
		"\"mapped\":%s,\"visible\":%s,\"mode_pending\":%s,\"transition_pending\":%s}",
		(int32_t)get_u32(payload + 4), (int32_t)get_u32(payload + 8),
		get_u32(payload + 12), get_u32(payload + 16),
		(unsigned long long)get_u64(payload + 20),
		flags & GUI_PROTOCOL_QUERY_FOCUSED ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_MINIMIZED ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_MAXIMIZED ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_FULLSCREEN ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_MAPPED ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_VISIBLE ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_MODE_PENDING ? "true" : "false",
		flags & GUI_PROTOCOL_QUERY_TRANSITION_PENDING ? "true" : "false") < 0)
		return -1;
	return 0;

malformed:
	errno = EPROTO;
	return -1;
}

static int parse_u32(const char *text, uint32_t *value)
{
	char *end;
	unsigned long parsed;

	if (text == NULL || *text == '\0')
		return -1;
	for (const char *cursor = text; *cursor != '\0'; cursor++)
		if (*cursor < '0' || *cursor > '9')
			return -1;
	errno = 0;
	parsed = strtoul(text, &end, 10);
	if (errno != 0 || *end != '\0' || parsed > UINT32_MAX)
		return -1;
	*value = (uint32_t)parsed;
	return 0;
}

static int parse_options(int argc, char **argv, query_options *options)
{
	int index = 1;
	int saw_id = 0;
	int saw_title = 0;
	const char *object = "all";

	*options = (query_options) { .kind = GUI_PROTOCOL_QUERY_ALL,
		.timeout_ms = WM_QUERY_DEFAULT_TIMEOUT_MS };
	if (index < argc && strcmp(argv[index], "--timeout-ms") == 0) {
		uint32_t timeout;

		if (++index >= argc || parse_u32(argv[index++], &timeout) < 0 ||
		    timeout == 0 || timeout > 60000)
			return -1;
		options->timeout_ms = (int)timeout;
	}
	if (index < argc)
		object = argv[index++];
	if (strcmp(object, "all") == 0) {
		options->kind = GUI_PROTOCOL_QUERY_ALL;
	} else if (strcmp(object, "windows") == 0) {
		options->kind = GUI_PROTOCOL_QUERY_WINDOWS;
	} else if (strcmp(object, "cursor") == 0) {
		options->kind = GUI_PROTOCOL_QUERY_CURSOR;
	} else if (strcmp(object, "screen") == 0) {
		options->kind = GUI_PROTOCOL_QUERY_SCREEN;
	} else if (strcmp(object, "window") == 0) {
		options->kind = GUI_PROTOCOL_QUERY_WINDOW_OBJECT;
	} else {
		return -1;
	}
	while (index < argc) {
		const char *field = argv[index++];
		const char *equal = strchr(field, '=');
		size_t key_bytes;

		if (equal == NULL || equal == field)
			return -1;
		key_bytes = (size_t)(equal - field);
		if (key_bytes == 2 && memcmp(field, "id", 2) == 0 && !saw_id) {
			if (parse_u32(equal + 1, &options->window_id) < 0 ||
			    options->window_id == 0)
				return -1;
			options->selector_flags |= GUI_PROTOCOL_QUERY_SELECT_ID;
			saw_id = 1;
		} else if (key_bytes == 5 && memcmp(field, "title", 5) == 0 &&
			   !saw_title) {
			size_t title_bytes = strlen(equal + 1);

			if (title_bytes > GUI_PROTOCOL_MAX_TITLE_BYTES)
				return -1;
			options->title = (const uint8_t *)equal + 1;
			options->title_bytes = (uint16_t)title_bytes;
			if (title_bytes != 0 &&
			    !gui_protocol_text_valid(options->title, options->title_bytes))
				return -1;
			options->selector_flags |= GUI_PROTOCOL_QUERY_SELECT_TITLE;
			saw_title = 1;
		} else {
			return -1;
		}
	}
	if ((options->kind == GUI_PROTOCOL_QUERY_WINDOW_OBJECT) !=
	    (options->selector_flags != 0))
		return -1;
	return 0;
}

static int append_query_result(gui_protocol_query_kind kind,
			       const uint8_t *begin, uint32_t result_count)
{
	switch (kind) {
	case GUI_PROTOCOL_QUERY_ALL:
		return json_appendf("{\"screen\":{\"width\":%u,\"height\":%u},"
			"\"cursor\":{\"x\":%u,\"y\":%u,\"shape\":\"%s\"},"
			"\"windows\":[", get_u32(begin), get_u32(begin + 4),
			get_u32(begin + 8), get_u32(begin + 12),
			cursor_shape_name(get_u32(begin + 16)));
	case GUI_PROTOCOL_QUERY_WINDOWS:
		return json_appendf("{\"count\":%u}", get_u32(begin + 20));
	case GUI_PROTOCOL_QUERY_CURSOR:
		return json_appendf("{\"x\":%u,\"y\":%u,\"shape\":\"%s\"}",
			get_u32(begin + 8), get_u32(begin + 12),
			cursor_shape_name(get_u32(begin + 16)));
	case GUI_PROTOCOL_QUERY_SCREEN:
		return json_appendf("{\"width\":%u,\"height\":%u}",
			get_u32(begin), get_u32(begin + 4));
	case GUI_PROTOCOL_QUERY_WINDOW_OBJECT:
		return json_appendf("{\"matches\":%u,\"windows\":[", result_count);
	}
	errno = EPROTO;
	return -1;
}

static int query_wm(int fd, const query_options *options)
{
	uint8_t request[sizeof(gui_protocol_wire_query_request) +
		GUI_PROTOCOL_MAX_TITLE_BYTES] = { 0 };
	gui_protocol_header header;
	uint8_t *payload;
	size_t payload_bytes;
	uint32_t total_windows;
	uint32_t result_count;
	size_t seen_window_ids = 0;
	int first = 1;

	put_u16(request, (uint16_t)options->kind);
	put_u16(request + 2, options->selector_flags);
	put_u32(request + 4, options->window_id);
	put_u16(request + 8, options->title_bytes);
	if (options->title_bytes != 0)
		memcpy(request + sizeof(gui_protocol_wire_query_request), options->title,
			options->title_bytes);
	/* Each request selects only the object needed by the test predicate. */
	if (send_message(fd, GUI_PROTOCOL_QUERY_SNAPSHOT, request,
			sizeof(gui_protocol_wire_query_request) + options->title_bytes) < 0 ||
	    read_message(fd, &header, &payload, &payload_bytes) < 0)
		return -1;
	if (header.type == GUI_PROTOCOL_ERROR &&
	    payload_bytes == sizeof(gui_protocol_wire_error)) {
		fprintf(stderr, "wm-query: request rejected: %d\n",
			(int32_t)get_u32(payload));
		errno = EPROTO;
		return -1;
	}
	if (header.type != GUI_PROTOCOL_QUERY_BEGIN ||
	    payload_bytes != sizeof(gui_protocol_wire_query_begin))
		goto malformed;
	if (get_u32(payload) == 0 || get_u32(payload + 4) == 0 ||
	    get_u32(payload + 8) >= get_u32(payload) ||
	    get_u32(payload + 12) >= get_u32(payload + 4))
		goto malformed;
	total_windows = get_u32(payload + 20);
	result_count = get_u32(payload + 24);
	if (result_count > total_windows ||
	    result_count > WM_QUERY_MAX_WINDOWS ||
	    (options->kind == GUI_PROTOCOL_QUERY_ALL && result_count != total_windows) ||
	    (options->kind != GUI_PROTOCOL_QUERY_ALL &&
	     options->kind != GUI_PROTOCOL_QUERY_WINDOW_OBJECT && result_count != 0))
		goto malformed;
	if (append_query_result(options->kind, payload, result_count) < 0)
		return -1;
	while (result_count != 0) {
		uint32_t window_id;

		if (read_message(fd, &header, &payload, &payload_bytes) < 0)
			return -1;
		if (header.type != GUI_PROTOCOL_QUERY_WINDOW ||
		    payload_bytes < sizeof(gui_protocol_wire_query_window))
			goto malformed;
		window_id = get_u32(payload);
		if (window_id == 0 || get_u32(payload + 12) == 0 ||
		    get_u32(payload + 16) == 0 || get_u64(payload + 20) == 0 ||
		    seen_window_ids >= WM_QUERY_MAX_WINDOWS)
			goto malformed;
		for (size_t index = 0; index < seen_window_ids; index++)
			if (query_window_ids[index] == window_id)
				goto malformed;
		query_window_ids[seen_window_ids++] = window_id;
		if (append_window(payload, payload_bytes, first) < 0)
			goto malformed;
		first = 0;
		result_count--;
	}
	if (read_message(fd, &header, &payload, &payload_bytes) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_QUERY_END || payload_bytes != 0)
		goto malformed;
	if ((options->kind == GUI_PROTOCOL_QUERY_ALL ||
	     options->kind == GUI_PROTOCOL_QUERY_WINDOW_OBJECT) && json_appendf("]}") < 0)
		return -1;
	return json_appendf("\n");

malformed:
	errno = EPROTO;
	return -1;
}

int main(int argc, char **argv)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	uint8_t hello[sizeof(gui_protocol_wire_hello)] = { 0 };
	gui_protocol_header header;
	query_options options;
	uint8_t *payload;
	size_t payload_bytes;
	int fd = -1;
	int status = 1;

	if (parse_options(argc, argv, &options) < 0) {
		fprintf(stderr, "usage: wm-query [--timeout-ms N] [all|windows|cursor|screen|window id=N title=TEXT]\n");
		return 2;
	}
	if (clock_gettime(CLOCK_MONOTONIC, &io_deadline) < 0)
		goto out;
	io_deadline.tv_sec += options.timeout_ms / 1000;
	io_deadline.tv_nsec += (long)(options.timeout_ms % 1000) * 1000000L;
	if (io_deadline.tv_nsec >= 1000000000L) {
		io_deadline.tv_sec++;
		io_deadline.tv_nsec -= 1000000000L;
	}
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		goto out;
	memcpy(address.sun_path, WM_SOCKET_PATH, sizeof(WM_SOCKET_PATH));
	if (connect_with_deadline(fd, (const struct sockaddr *)&address,
			  sizeof(address.sun_family) + sizeof(WM_SOCKET_PATH)) < 0)
		goto out;
	put_u16(hello, GUI_PROTOCOL_VERSION_MAJOR);
	put_u16(hello + 2, GUI_PROTOCOL_VERSION_MINOR);
	if (send_message(fd, GUI_PROTOCOL_HELLO, hello, sizeof(hello)) < 0 ||
	    read_message(fd, &header, &payload, &payload_bytes) < 0)
		goto out;
	if (header.type != GUI_PROTOCOL_HELLO_REPLY || payload_bytes != sizeof(hello) ||
	    get_u16(payload) != GUI_PROTOCOL_VERSION_MAJOR ||
	    get_u16(payload + 2) > GUI_PROTOCOL_VERSION_MINOR) {
		errno = EPROTO;
		goto out;
	}
	if (query_wm(fd, &options) < 0)
		goto out;
	if (fwrite(json_output, 1, json_output_bytes, stdout) != json_output_bytes)
		goto out;
	status = 0;
out:
	if (fd >= 0)
		close(fd);
	if (status != 0) {
		if (errno == 0)
			errno = EPROTO;
		perror("wm-query");
	}
	return status;
}
