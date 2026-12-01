#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <gui/protocol.h>

static uint8_t frame[GUI_PROTOCOL_MAX_MESSAGE_SIZE];
static volatile sig_atomic_t stop_requested;

static void request_stop(int signal_number)
{
	(void)signal_number;
	stop_requested = 1;
}

static void write_full(int descriptor, const void *buffer, size_t byte_count)
{
	const uint8_t *bytes = buffer;

	while (byte_count != 0) {
		ssize_t count = write(descriptor, bytes, byte_count);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			_exit(1);
		bytes += count;
		byte_count -= (size_t)count;
	}
}

static void read_full(int descriptor, void *buffer, size_t byte_count)
{
	uint8_t *bytes = buffer;

	while (byte_count != 0) {
		ssize_t count = read(descriptor, bytes, byte_count);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			_exit(1);
		bytes += count;
		byte_count -= (size_t)count;
	}
}

static uint32_t get_u32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
		(uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void put_u32(uint8_t *bytes, uint32_t value)
{
	for (unsigned int index = 0; index < 4; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static void read_frame(int descriptor, gui_protocol_type expected)
{
	gui_protocol_header header;

	read_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE);
	if (gui_protocol_decode_header(frame, GUI_PROTOCOL_HEADER_SIZE, &header) < 0 ||
	    header.type != expected || header.length > sizeof(frame))
		_exit(1);
	read_full(descriptor, frame + GUI_PROTOCOL_HEADER_SIZE,
		header.length - GUI_PROTOCOL_HEADER_SIZE);
}

static void create_window(int descriptor, int advertise_text_commit,
		  int advertise_text_cursor, uint32_t position_x,
		  uint32_t position_y, uint32_t height)
{
	if (gui_protocol_encode_hello(frame, sizeof(frame),
		&(gui_protocol_hello) { GUI_PROTOCOL_VERSION_MAJOR,
			GUI_PROTOCOL_VERSION_MINOR }) < 0)
		_exit(1);
	write_full(descriptor, frame, 12);
	read_frame(descriptor, GUI_PROTOCOL_HELLO_REPLY);
	if (advertise_text_commit) {
		if (gui_protocol_encode_header(frame, sizeof(frame), GUI_PROTOCOL_CAPABILITIES,
			sizeof(gui_protocol_wire_capabilities)) < 0)
			_exit(1);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE, GUI_PROTOCOL_CAP_TEXT_COMMIT |
			(advertise_text_cursor ? GUI_PROTOCOL_CAP_TEXT_CURSOR : 0));
		write_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE +
			sizeof(gui_protocol_wire_capabilities));
		read_frame(descriptor, GUI_PROTOCOL_CAPABILITIES_REPLY);
		if ((get_u32(frame + GUI_PROTOCOL_HEADER_SIZE) & GUI_PROTOCOL_CAP_TEXT_COMMIT) == 0 ||
		    (advertise_text_cursor &&
		     (get_u32(frame + GUI_PROTOCOL_HEADER_SIZE) &
		      GUI_PROTOCOL_CAP_TEXT_CURSOR) == 0))
			_exit(1);
	}
	if (gui_protocol_encode_header(frame, sizeof(frame), GUI_PROTOCOL_WINDOW_CREATE,
		sizeof(gui_protocol_wire_window_create)) < 0)
		_exit(1);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE, 1);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 4, 240);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 8, height);
	frame[GUI_PROTOCOL_HEADER_SIZE + 12] = 0;
	frame[GUI_PROTOCOL_HEADER_SIZE + 13] = 0;
	frame[GUI_PROTOCOL_HEADER_SIZE + 14] = 0;
	frame[GUI_PROTOCOL_HEADER_SIZE + 15] = 0;
	write_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_window_create));
	read_frame(descriptor, GUI_PROTOCOL_WINDOW_CREATE_REPLY);
	uint32_t window_id = get_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 4);
	if (window_id == 0)
		_exit(1);
	read_frame(descriptor, GUI_PROTOCOL_WINDOW_FOCUS);
	read_frame(descriptor, GUI_PROTOCOL_INPUT_RESET);
	if (gui_protocol_encode_header(frame, sizeof(frame), GUI_PROTOCOL_WINDOW_MOVE,
		sizeof(gui_protocol_wire_window_move)) < 0)
		_exit(1);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE, window_id);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 4, position_x);
	put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 8, position_y);
	write_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_window_move));
	if (advertise_text_cursor) {
		if (gui_protocol_encode_header(frame, sizeof(frame),
			GUI_PROTOCOL_WINDOW_TEXT_CURSOR,
			sizeof(gui_protocol_wire_window_text_cursor)) < 0)
			_exit(1);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE, window_id);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 4, 120);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 8, 30);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 12, 2);
		put_u32(frame + GUI_PROTOCOL_HEADER_SIZE + 16, 16);
		write_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE +
			sizeof(gui_protocol_wire_window_text_cursor));
	}
}

static int open_log(const char *path)
{
	return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
}

static void append_event(const uint8_t *message, size_t bytes,
			 const char *commit_path, const char *key_path)
{
	gui_protocol_header header;

	if (gui_protocol_decode_header(message, bytes, &header) < 0)
		_exit(1);
	if (header.type == GUI_PROTOCOL_TEXT_COMMIT) {
		gui_protocol_text_commit commit;
		int output = open(commit_path, O_WRONLY | O_CREAT | O_APPEND, 0666);

		if (output < 0 || gui_protocol_decode_text_commit(message, bytes, &commit) < 0) {
			if (output >= 0)
				close(output);
			_exit(1);
		}
		write_full(output, commit.text, commit.text_bytes);
		close(output);
	} else if (header.type == GUI_PROTOCOL_INPUT_EVENT &&
		   get_u32(message + GUI_PROTOCOL_HEADER_SIZE + 4) == 0) {
		uint32_t keysym = get_u32(message + GUI_PROTOCOL_HEADER_SIZE + 8);

		if (keysym <= 0x7f) {
			int output = open(key_path, O_WRONLY | O_CREAT | O_APPEND, 0666);

			if (output >= 0) {
				uint8_t value = (uint8_t)keysym;

				write_full(output, &value, 1);
				close(output);
			}
		}
	}
}

int main(int argc, char **argv)
{
	int advertise_text_commit = 1;
	int advertise_text_cursor = 0;
	uint32_t position_x = 64;
	uint32_t position_y = 64;
	uint32_t window_height = 120;
	int argument_index = 1;
	const char *ready_path;
	const char *commit_path;
	const char *key_path;
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct sigaction action = { .sa_handler = request_stop };
	struct pollfd poll_descriptor;
	int descriptor;
	int ready_descriptor;

	if (argc == 5 && !strcmp(argv[1], "--unsupported")) {
		advertise_text_commit = 0;
		argument_index++;
	} else if (argc == 5 && !strcmp(argv[1], "--edge")) {
		advertise_text_cursor = 1;
		position_x = 780;
		position_y = 692;
		window_height = 48;
		argument_index++;
	}
	if (argc != argument_index + 3) {
		fprintf(stderr, "usage: gui-ime-client [--unsupported|--edge] READY COMMITS KEYS\n");
		return 2;
	}
	ready_path = argv[argument_index];
	commit_path = argv[argument_index + 1];
	key_path = argv[argument_index + 2];
	descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return 1;
	strcpy(address.sun_path, "/tmp/mario-wm.sock");
	if (connect(descriptor, (struct sockaddr *)&address, sizeof(address)) < 0)
		return 1;
	if (sigaction(SIGTERM, &action, NULL) < 0 || sigaction(SIGINT, &action, NULL) < 0)
		return 1;
	ready_descriptor = open_log(commit_path);
	if (ready_descriptor < 0)
		return 1;
	close(ready_descriptor);
	ready_descriptor = open_log(key_path);
	if (ready_descriptor < 0)
		return 1;
	close(ready_descriptor);
	create_window(descriptor, advertise_text_commit, advertise_text_cursor,
		position_x, position_y, window_height);
	ready_descriptor = open(ready_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (ready_descriptor < 0)
		return 1;
	close(ready_descriptor);
	puts("gui-ime-client: ready");
	fflush(stdout);
	poll_descriptor = (struct pollfd) { .fd = descriptor, .events = POLLIN };
	while (!stop_requested) {
		int ready = poll(&poll_descriptor, 1, 100);

		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			return 1;
		if (ready == 0)
			continue;
		read_full(descriptor, frame, GUI_PROTOCOL_HEADER_SIZE);
		gui_protocol_header header;
		if (gui_protocol_decode_header(frame, GUI_PROTOCOL_HEADER_SIZE, &header) < 0 ||
		    header.length > sizeof(frame))
			return 1;
		read_full(descriptor, frame + GUI_PROTOCOL_HEADER_SIZE,
			header.length - GUI_PROTOCOL_HEADER_SIZE);
		append_event(frame, header.length, commit_path, key_path);
		poll_descriptor.revents = 0;
	}
	close(descriptor);
	return 0;
}
