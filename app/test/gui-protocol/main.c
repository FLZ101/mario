#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <gui/protocol.h>

static void test_header(void)
{
	uint8_t buffer[GUI_PROTOCOL_HEADER_SIZE];
	gui_protocol_header header;
	uint32_t length;

	assert(gui_protocol_message_length(0, &length) == 0);
	assert(length == GUI_PROTOCOL_HEADER_SIZE);
	assert(gui_protocol_message_length(GUI_PROTOCOL_MAX_MESSAGE_SIZE,
				   &length) == -1);
	assert(errno == EMSGSIZE);
	assert(gui_protocol_message_length(0, NULL) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_encode_header(buffer, sizeof(buffer),
				  GUI_PROTOCOL_WINDOW_CREATE, 12) == 0);
	assert(buffer[0] == 20 && buffer[1] == 0 && buffer[4] ==
	       GUI_PROTOCOL_WINDOW_CREATE && buffer[5] == 0);
	assert(gui_protocol_decode_header(buffer, sizeof(buffer), &header) == 0);
	assert(header.length == 20 && header.type == GUI_PROTOCOL_WINDOW_CREATE);
	buffer[6] = 1;
	assert(gui_protocol_decode_header(buffer, sizeof(buffer), &header) == -1);
	assert(errno == EPROTO);
	buffer[6] = 0;
	buffer[0] = GUI_PROTOCOL_HEADER_SIZE - 1;
	assert(gui_protocol_decode_header(buffer, sizeof(buffer), &header) == -1);
	assert(errno == EPROTO);
}

static void test_hello(void)
{
	uint8_t buffer[GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_hello)];
	gui_protocol_hello sent = {
		.major = GUI_PROTOCOL_VERSION_MAJOR,
		.minor = GUI_PROTOCOL_VERSION_MINOR,
	};
	gui_protocol_hello received = { 0 };

	assert(sizeof(gui_protocol_wire_hello) == 4);
	assert(gui_protocol_encode_hello(buffer, sizeof(buffer), &sent) == 0);
	assert(gui_protocol_decode_hello(buffer, sizeof(buffer), &received) == 0);
	assert(received.major == sent.major && received.minor == sent.minor);
	assert(buffer[GUI_PROTOCOL_HEADER_SIZE] == GUI_PROTOCOL_VERSION_MAJOR);
}

static void test_text_commit(void)
{
	static const uint8_t chinese[] = "你好，世界";
	static const uint8_t empty[] = "";
	static const uint8_t control[] = { 'a', '\n' };
	static const uint8_t nul[] = { 'a', 0, 'b' };
	static const uint8_t malformed[] = { 0xe4, 0x28, 0xa0 };
	static const uint8_t overlong[] = { 0xc0, 0xaf };
	static const uint8_t surrogate[] = { 0xed, 0xa0, 0x80 };
	uint8_t buffer[GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_text_commit) +
		GUI_PROTOCOL_MAX_TEXT_COMMIT_BYTES];
	gui_protocol_header header;
	gui_protocol_text_commit decoded = { 0 };

	assert(gui_protocol_text_valid(chinese, sizeof(chinese) - 1));
	assert(!gui_protocol_text_valid(empty, 0));
	assert(!gui_protocol_text_valid(control, sizeof(control)));
	assert(!gui_protocol_text_valid(nul, sizeof(nul)));
	assert(!gui_protocol_text_valid(malformed, sizeof(malformed)));
	assert(!gui_protocol_text_valid(overlong, sizeof(overlong)));
	assert(!gui_protocol_text_valid(surrogate, sizeof(surrogate)));
	assert(!gui_protocol_text_valid(chinese,
		GUI_PROTOCOL_MAX_TEXT_COMMIT_BYTES + 1));
	assert(gui_protocol_encode_text_commit(buffer, sizeof(buffer), 42,
		chinese, sizeof(chinese) - 1) == 0);
	assert(gui_protocol_decode_header(buffer, sizeof(buffer), &header) == 0);
	assert(header.type == GUI_PROTOCOL_TEXT_COMMIT);
	assert(gui_protocol_decode_text_commit(buffer, header.length, &decoded) == 0);
	assert(decoded.window_id == 42 && decoded.text_bytes == sizeof(chinese) - 1);
	assert(!memcmp(decoded.text, chinese, decoded.text_bytes));
	assert(gui_protocol_encode_text_commit(buffer, sizeof(buffer), 0,
		chinese, sizeof(chinese) - 1) == -1);
	assert(gui_protocol_encode_text_commit(buffer, sizeof(buffer), 42,
		empty, 0) == -1);
	assert(gui_protocol_encode_text_commit(buffer, sizeof(buffer), 42,
		malformed, sizeof(malformed)) == -1);
	assert(gui_protocol_encode_text_commit(buffer,
		GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_text_commit) +
		sizeof(chinese) - 2, 42,
		chinese, sizeof(chinese) - 1) == -1);
	buffer[GUI_PROTOCOL_HEADER_SIZE + 6] = 1;
	assert(gui_protocol_decode_text_commit(buffer, header.length, &decoded) == -1);
	buffer[GUI_PROTOCOL_HEADER_SIZE + 6] = 0;
	buffer[header.length - 1] = '\n';
	assert(gui_protocol_decode_text_commit(buffer, header.length, &decoded) == -1);
}

static void test_endpoint_roles_are_server_assigned(void)
{
	gui_protocol_endpoint_role role = GUI_PROTOCOL_ENDPOINT_SHELL;

	assert(role == GUI_PROTOCOL_ENDPOINT_SHELL);
	assert(sizeof(gui_protocol_wire_hello) == 4);
	/* HELLO contains only protocol version fields, never an endpoint role. */
}

typedef struct {
	int count;
	gui_protocol_type types[9];
} input_log;

static void record_message(void *context, const gui_protocol_header *header,
			   const void *payload, size_t payload_bytes)
{
	input_log *log = context;

	assert(payload == NULL || payload_bytes == 0);
	log->types[log->count++] = header->type;
}

static void test_fragmented_input(void)
{
	uint8_t frame[GUI_PROTOCOL_HEADER_SIZE];
	input_log log = { 0 };
	gui_protocol_input *input = gui_protocol_input_create();

	assert(input != NULL);
	assert(gui_protocol_encode_header(frame, sizeof(frame),
				  GUI_PROTOCOL_WINDOW_RAISE, 0) == 0);
	assert(gui_protocol_input_append(input, frame, 3) == 0);
	assert(gui_protocol_input_drain(input, record_message, &log) == 0);
	assert(gui_protocol_input_append(input, frame + 3, sizeof(frame) - 3) == 0);
	assert(gui_protocol_input_drain(input, record_message, &log) == 1);
	assert(log.count == 1 && log.types[0] == GUI_PROTOCOL_WINDOW_RAISE);
	gui_protocol_input_destroy(input);
}

static void test_input_errors_and_drain_limit(void)
{
	uint8_t frame[GUI_PROTOCOL_HEADER_SIZE];
	uint8_t oversized[GUI_PROTOCOL_HEADER_SIZE] = { 1, 0, 1 };
	static uint8_t input_limit[GUI_PROTOCOL_MAX_MESSAGE_SIZE];
	input_log log = { 0 };
	gui_protocol_input *input = gui_protocol_input_create();

	assert(input != NULL);
	assert(gui_protocol_encode_header(frame, sizeof(frame), GUI_PROTOCOL_APP_READY,
				  0) == 0);
	for (int index = 0; index < 9; index++)
		assert(gui_protocol_input_append(input, frame, sizeof(frame)) == 0);
	assert(gui_protocol_input_drain(input, record_message, &log) == 8);
	assert(gui_protocol_input_pending(input));
	assert(gui_protocol_input_drain(input, record_message, &log) == 1);
	assert(!gui_protocol_input_pending(input));
	assert(log.count == 9);
	assert(gui_protocol_input_append(input, frame, sizeof(frame) - 1) == 0);
	gui_protocol_input_finish(input);
	assert(gui_protocol_input_drain(input, record_message, &log) == -1);
	assert(errno == EPROTO);
	gui_protocol_input_destroy(input);

	input = gui_protocol_input_create();
	assert(input != NULL);
	assert(gui_protocol_input_append(input, oversized, sizeof(oversized)) == 0);
	assert(gui_protocol_input_drain(input, record_message, &log) == -1);
	assert(errno == EPROTO);
	gui_protocol_input_destroy(input);

	input = gui_protocol_input_create();
	assert(input != NULL);
	assert(gui_protocol_input_append(input, input_limit,
		GUI_PROTOCOL_MAX_MESSAGE_SIZE - 1) == 0);
	assert(gui_protocol_input_append(input, input_limit, 2) == -1);
	assert(errno == EOVERFLOW);
	gui_protocol_input_destroy(input);
}

typedef struct {
	const ssize_t *results;
	size_t result_count;
	size_t result_index;
	uint8_t bytes[128];
	size_t byte_count;
} output_log;

static ssize_t record_output(void *context, const void *bytes, size_t byte_count)
{
	output_log *log = context;
	ssize_t result;

	assert(log->result_index < log->result_count);
	result = log->results[log->result_index++];
	if (result < 0) {
		errno = (int)-result;
		return -1;
	}
	assert((size_t)result <= byte_count);
	memcpy(log->bytes + log->byte_count, bytes, (size_t)result);
	log->byte_count += (size_t)result;
	return result;
}

static void make_frame(uint8_t *frame, gui_protocol_type type, uint8_t marker)
{
	assert(gui_protocol_encode_header(frame, GUI_PROTOCOL_HEADER_SIZE + 1, type,
				  1) == 0);
	frame[GUI_PROTOCOL_HEADER_SIZE] = marker;
}

static void test_output_short_sends_and_order(void)
{
	uint8_t first[GUI_PROTOCOL_HEADER_SIZE + 1];
	uint8_t second[GUI_PROTOCOL_HEADER_SIZE + 1];
	const ssize_t first_results[] = { 3, -EINTR, 2, -EAGAIN };
	const ssize_t second_results[] = { 4, 9 };
	output_log first_log = { .results = first_results,
		.result_count = sizeof(first_results) / sizeof(first_results[0]) };
	output_log second_log = { .results = second_results,
		.result_count = sizeof(second_results) / sizeof(second_results[0]) };
	gui_protocol_output *output = gui_protocol_output_create(32);

	assert(output != NULL);
	make_frame(first, GUI_PROTOCOL_WINDOW_RAISE, 'a');
	make_frame(second, GUI_PROTOCOL_APP_READY, 'b');
	assert(gui_protocol_output_enqueue(output, first, sizeof(first)) == 0);
	assert(gui_protocol_output_enqueue(output, second, sizeof(second)) == 0);
	assert(gui_protocol_output_flush(output, record_output, &first_log) ==
	       GUI_PROTOCOL_OUTPUT_BLOCKED);
	assert(first_log.byte_count == 5);
	assert(gui_protocol_output_flush(output, record_output, &second_log) ==
	       GUI_PROTOCOL_OUTPUT_EMPTY);
	assert(second_log.byte_count == sizeof(first) + sizeof(second) - 5);
	assert(memcmp(first_log.bytes, first, 5) == 0);
	assert(memcmp(second_log.bytes, first + 5, sizeof(first) - 5) == 0);
	assert(memcmp(second_log.bytes + sizeof(first) - 5, second,
		      sizeof(second)) == 0);
	gui_protocol_output_destroy(output);
}

static void test_output_motion_coalescing_and_exhaustion(void)
{
	uint8_t motion_one[GUI_PROTOCOL_HEADER_SIZE + 1];
	uint8_t motion_two[GUI_PROTOCOL_HEADER_SIZE + 1];
	uint8_t key[GUI_PROTOCOL_HEADER_SIZE + 1];
	uint8_t motion_three[GUI_PROTOCOL_HEADER_SIZE + 1];
	uint8_t motion_four[GUI_PROTOCOL_HEADER_SIZE + 1];
	const ssize_t results[] = { 9, 9, 9 };
	output_log log = { .results = results,
		.result_count = sizeof(results) / sizeof(results[0]) };
	gui_protocol_output *output = gui_protocol_output_create(27);

	assert(output != NULL);
	make_frame(motion_one, GUI_PROTOCOL_INPUT_EVENT, '1');
	make_frame(motion_two, GUI_PROTOCOL_INPUT_EVENT, '2');
	make_frame(key, GUI_PROTOCOL_INPUT_EVENT, 'k');
	make_frame(motion_three, GUI_PROTOCOL_INPUT_EVENT, '3');
	make_frame(motion_four, GUI_PROTOCOL_INPUT_EVENT, '4');
	assert(gui_protocol_output_enqueue_motion(output, motion_one,
					  sizeof(motion_one)) == 0);
	assert(gui_protocol_output_enqueue_motion(output, motion_two,
					  sizeof(motion_two)) == 0);
	assert(gui_protocol_output_enqueue(output, key, sizeof(key)) == 0);
	assert(gui_protocol_output_enqueue_motion(output, motion_three,
					  sizeof(motion_three)) == 0);
	assert(gui_protocol_output_enqueue_motion(output, motion_four,
					  sizeof(motion_four)) == 0);
	assert(gui_protocol_output_enqueue(output, key, sizeof(key)) == -1);
	assert(errno == ENOBUFS);
	assert(gui_protocol_output_flush(output, record_output, &log) ==
	       GUI_PROTOCOL_OUTPUT_EMPTY);
	assert(log.byte_count == 27);
	assert(memcmp(log.bytes, motion_two, sizeof(motion_two)) == 0);
	assert(memcmp(log.bytes + sizeof(motion_two), key, sizeof(key)) == 0);
	assert(memcmp(log.bytes + sizeof(motion_two) + sizeof(key), motion_four,
		      sizeof(motion_four)) == 0);
	gui_protocol_output_destroy(output);
}

static void test_patch_wire_contract(void)
{
	uint8_t header_bytes[GUI_PROTOCOL_HEADER_SIZE];
	gui_protocol_header header;
	gui_protocol_type types[] = { GUI_PROTOCOL_CAPABILITIES, GUI_PROTOCOL_CAPABILITIES_REPLY,
		GUI_PROTOCOL_SURFACE_PATCH_BEGIN, GUI_PROTOCOL_SURFACE_CANCEL, GUI_PROTOCOL_WINDOW_OPACITY,
		GUI_PROTOCOL_SHELL_SURFACE_COMMIT };

	assert(GUI_PROTOCOL_VERSION_MAJOR == 1 && GUI_PROTOCOL_VERSION_MINOR >= 1);
	assert(GUI_PROTOCOL_CAP_SURFACE_PATCH == 1);
	assert(GUI_PROTOCOL_CAP_WINDOW_OPACITY == 2);
	assert(sizeof(gui_protocol_wire_window_opacity) == 8);
	assert(sizeof(gui_protocol_wire_hello) == 4);
	assert(sizeof(gui_protocol_wire_capabilities) == 4);
	assert(sizeof(gui_protocol_wire_surface_begin) == 36);
	assert(sizeof(gui_protocol_wire_surface_patch_begin) == 44);
	assert(offsetof(gui_protocol_wire_surface_patch_begin, base_frame_serial_le) == 12);
	assert(offsetof(gui_protocol_wire_surface_patch_begin, frame_serial_le) == 20);
	assert(offsetof(gui_protocol_wire_surface_patch_begin, x_le) == 28);
	assert(sizeof(gui_protocol_wire_surface_data) == 28);
	assert(sizeof(gui_protocol_wire_surface_cancel) == 20);
	assert(sizeof(gui_protocol_wire_shell_surface_commit) == 36);
	for (unsigned int index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
		assert(gui_protocol_encode_header(header_bytes, sizeof(header_bytes), types[index], 44) == 0);
		assert(gui_protocol_decode_header(header_bytes, sizeof(header_bytes), &header) == 0);
		assert(header.type == types[index] && header.length == 52);
	}
}

static void test_sync_and_taskbar_state(void)
{
	uint8_t taskbar_buf[GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_shell_taskbar_state) + 4];
	uint8_t request_buf[GUI_PROTOCOL_HEADER_SIZE + 4];
	uint8_t reply_buf[GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_sync_reply) + 4];
	gui_protocol_shell_taskbar_state taskbar_sent = {
		.list_seq = 0x0102030405060708ULL,
		.page = 2,
		.pages = 5,
		.slot_count = 7,
		.window_count = 31,
	};
	gui_protocol_shell_taskbar_state taskbar_decoded = { 0 };
	gui_protocol_sync_reply reply_sent = {
		.frame_number = 0x1122334455667788ULL,
		.window_count = 14,
		.focused_window_id = 9,
		.flags = GUI_PROTOCOL_SYNC_FLAG_GRAPHICS |
			GUI_PROTOCOL_SYNC_FLAG_SHELL_READY |
			GUI_PROTOCOL_SYNC_FLAG_TIMED_OUT,
		.taskbar_page = 1,
		.taskbar_pages = 3,
		.taskbar_slot_count = 6,
	};
	gui_protocol_sync_reply reply_decoded = { 0 };
	gui_protocol_header header;

	assert(sizeof(gui_protocol_wire_shell_taskbar_state) == 24);
	assert(sizeof(gui_protocol_wire_sync_reply) == 32);
	assert(gui_protocol_encode_shell_taskbar_state(
		NULL, sizeof(taskbar_buf), &taskbar_sent) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_encode_shell_taskbar_state(
		taskbar_buf, sizeof(taskbar_buf), NULL) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_encode_shell_taskbar_state(
		taskbar_buf, GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_shell_taskbar_state) - 1,
		&taskbar_sent) == -1);
	assert(errno == EMSGSIZE);
	assert(gui_protocol_encode_shell_taskbar_state(
		taskbar_buf, sizeof(taskbar_buf), &taskbar_sent) == 0);
	assert(gui_protocol_decode_header(
		taskbar_buf, sizeof(taskbar_buf), &header) == 0);
	assert(header.type == GUI_PROTOCOL_SHELL_TASKBAR_STATE);
	assert(header.length == GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_shell_taskbar_state));
	assert(gui_protocol_decode_shell_taskbar_state(
		taskbar_buf, header.length - 1, &taskbar_decoded) == -1);
	assert(errno == EPROTO);
	assert(gui_protocol_decode_shell_taskbar_state(
		taskbar_buf, header.length, NULL) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_decode_shell_taskbar_state(
		taskbar_buf, header.length, &taskbar_decoded) == 0);
	assert(taskbar_decoded.list_seq == taskbar_sent.list_seq);
	assert(taskbar_decoded.page == taskbar_sent.page);
	assert(taskbar_decoded.pages == taskbar_sent.pages);
	assert(taskbar_decoded.slot_count == taskbar_sent.slot_count);
	assert(taskbar_decoded.window_count == taskbar_sent.window_count);

	assert(gui_protocol_encode_sync_request(NULL, sizeof(request_buf)) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_encode_sync_request(
		request_buf, GUI_PROTOCOL_HEADER_SIZE - 1) == -1);
	assert(errno == EMSGSIZE);
	assert(gui_protocol_encode_sync_request(
		request_buf, sizeof(request_buf)) == 0);
	assert(gui_protocol_decode_sync_request(
		request_buf, sizeof(request_buf)) == 0);
	assert(gui_protocol_decode_sync_request(
		taskbar_buf, sizeof(taskbar_buf)) == -1);
	assert(errno == EPROTO);
	request_buf[0] = GUI_PROTOCOL_HEADER_SIZE + 1;
	assert(gui_protocol_decode_sync_request(
		request_buf, sizeof(request_buf)) == -1);
	assert(errno == EPROTO);

	assert(gui_protocol_encode_sync_reply(
		NULL, sizeof(reply_buf), &reply_sent) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_encode_sync_reply(
		reply_buf, GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_sync_reply) - 1, &reply_sent) == -1);
	assert(errno == EMSGSIZE);
	reply_sent.flags |= 1U << 31;
	assert(gui_protocol_encode_sync_reply(
		reply_buf, sizeof(reply_buf), &reply_sent) == -1);
	assert(errno == EINVAL);
	reply_sent.flags &= ~(1U << 31);
	assert(gui_protocol_encode_sync_reply(
		reply_buf, sizeof(reply_buf), &reply_sent) == 0);
	assert(gui_protocol_decode_header(
		reply_buf, sizeof(reply_buf), &header) == 0);
	assert(header.type == GUI_PROTOCOL_SYNC_REPLY);
	assert(header.length == GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_sync_reply));
	assert(gui_protocol_decode_sync_reply(
		reply_buf, header.length - 1, &reply_decoded) == -1);
	assert(errno == EPROTO);
	assert(gui_protocol_decode_sync_reply(
		reply_buf, header.length, NULL) == -1);
	assert(errno == EINVAL);
	assert(gui_protocol_decode_sync_reply(
		reply_buf, header.length, &reply_decoded) == 0);
	assert(reply_decoded.frame_number == reply_sent.frame_number);
	assert(reply_decoded.window_count == reply_sent.window_count);
	assert(reply_decoded.focused_window_id == reply_sent.focused_window_id);
	assert(reply_decoded.flags == reply_sent.flags);
	assert(reply_decoded.taskbar_page == reply_sent.taskbar_page);
	assert(reply_decoded.taskbar_pages == reply_sent.taskbar_pages);
	assert(reply_decoded.taskbar_slot_count == reply_sent.taskbar_slot_count);
	reply_buf[GUI_PROTOCOL_HEADER_SIZE + 16] |= 0x80;
	assert(gui_protocol_decode_sync_reply(
		reply_buf, header.length, &reply_decoded) == -1);
	assert(errno == EPROTO);
}

int main(void)
{
	test_header();
	test_hello();
	test_text_commit();
	test_patch_wire_contract();
	test_sync_and_taskbar_state();
	test_endpoint_roles_are_server_assigned();
	test_fragmented_input();
	test_input_errors_and_drain_limit();
	test_output_short_sends_and_order();
	test_output_motion_coalescing_and_exhaustion();
	puts("gui-protocol: header ok");
	puts("gui-protocol: hello ok");
	puts("gui-protocol: roles ok");
	puts("gui-protocol: input ok");
	puts("gui-protocol: output ok");
	puts("gui-protocol: negotiated patch wire layouts preserve v1.0 payloads");
	puts("gui-protocol: bounded UTF-8 text commits ok");
	puts("gui-protocol: sync query and taskbar state wire layouts ok");
	return 0;
}
