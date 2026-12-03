#include <errno.h>
#include <stdint.h>

#include <gui/protocol.h>

static void gui_protocol_put_u16(uint8_t *buffer, uint16_t value)
{
	buffer[0] = (uint8_t)value;
	buffer[1] = (uint8_t)(value >> 8);
}

static void gui_protocol_put_u32(uint8_t *buffer, uint32_t value)
{
	for (unsigned int index = 0; index < 4; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static void gui_protocol_put_u64(uint8_t *buffer, uint64_t value)
{
	for (unsigned int index = 0; index < 8; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static uint16_t gui_protocol_get_u16(const uint8_t *buffer)
{
	return (uint16_t)buffer[0] | (uint16_t)buffer[1] << 8;
}

static uint32_t gui_protocol_get_u32(const uint8_t *buffer)
{
	uint32_t value = 0;

	for (unsigned int index = 0; index < 4; index++)
		value |= (uint32_t)buffer[index] << (index * 8);
	return value;
}

static uint64_t gui_protocol_get_u64(const uint8_t *buffer)
{
	uint64_t value = 0;

	for (unsigned int index = 0; index < 8; index++)
		value |= (uint64_t)buffer[index] << (index * 8);
	return value;
}

static int gui_protocol_type_valid(uint16_t type)
{
	return type >= GUI_PROTOCOL_HELLO && type <= GUI_PROTOCOL_SYNC_REPLY;
}

int gui_protocol_text_valid(const void *text, size_t text_bytes)
{
	const uint8_t *bytes = text;
	size_t offset = 0;

	if (text == NULL || text_bytes == 0 ||
	    text_bytes > GUI_PROTOCOL_MAX_TEXT_COMMIT_BYTES) {
		errno = text_bytes > GUI_PROTOCOL_MAX_TEXT_COMMIT_BYTES ? EMSGSIZE : EINVAL;
		return 0;
	}
	while (offset < text_bytes) {
		uint32_t codepoint;
		uint8_t first = bytes[offset++];
		unsigned int continuation_count;

		if (first < 0x80) {
			codepoint = first;
			continuation_count = 0;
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
			errno = EILSEQ;
			return 0;
		}
		if (continuation_count > text_bytes - offset) {
			errno = EILSEQ;
			return 0;
		}
		for (unsigned int index = 0; index < continuation_count; index++) {
			uint8_t continuation = bytes[offset++];

			if ((continuation & 0xc0) != 0x80) {
				errno = EILSEQ;
				return 0;
			}
			codepoint = (codepoint << 6) | (continuation & 0x3f);
		}
		if ((continuation_count == 2 && codepoint < 0x800) ||
		    (continuation_count == 3 && codepoint < 0x10000) ||
		    (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
		    codepoint > 0x10ffff || codepoint < 0x20 ||
		    (codepoint >= 0x7f && codepoint <= 0x9f)) {
			errno = EILSEQ;
			return 0;
		}
	}
	return 1;
}

int gui_protocol_encode_text_commit(void *buffer, size_t buffer_bytes,
				    uint32_t window_id, const void *text,
				    size_t text_bytes)
{
	uint8_t *bytes = buffer;
	size_t payload_bytes;

	if (buffer == NULL || window_id == 0) {
		errno = EINVAL;
		return -1;
	}
	if (text_bytes > UINT16_MAX) {
		errno = EMSGSIZE;
		return -1;
	}
	if (!gui_protocol_text_valid(text, text_bytes))
		return -1;
	if (text_bytes > SIZE_MAX - sizeof(gui_protocol_wire_text_commit)) {
		errno = EMSGSIZE;
		return -1;
	}
	payload_bytes = sizeof(gui_protocol_wire_text_commit) + text_bytes;
	if (buffer_bytes < GUI_PROTOCOL_HEADER_SIZE + payload_bytes) {
		errno = EMSGSIZE;
		return -1;
	}
	if (gui_protocol_encode_header(buffer, buffer_bytes,
				       GUI_PROTOCOL_TEXT_COMMIT, payload_bytes) < 0)
		return -1;
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE, window_id);
	gui_protocol_put_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 4,
			     (uint16_t)text_bytes);
	gui_protocol_put_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 6, 0);
	for (size_t index = 0; index < text_bytes; index++)
		bytes[GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_text_commit) + index] =
			((const uint8_t *)text)[index];
	return 0;
}

int gui_protocol_decode_text_commit(const void *buffer, size_t buffer_bytes,
				    gui_protocol_text_commit *commit)
{
	const uint8_t *bytes = buffer;
	gui_protocol_header header;
	uint16_t text_bytes;

	if (commit == NULL || gui_protocol_decode_header(buffer, buffer_bytes, &header) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_TEXT_COMMIT ||
	    header.length < GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_text_commit) ||
	    buffer_bytes < header.length) {
		errno = EPROTO;
		return -1;
	}
	text_bytes = gui_protocol_get_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 4);
	if (gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE) == 0 ||
	    gui_protocol_get_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 6) != 0 ||
	    header.length != GUI_PROTOCOL_HEADER_SIZE + sizeof(gui_protocol_wire_text_commit) + text_bytes ||
	    !gui_protocol_text_valid(bytes + GUI_PROTOCOL_HEADER_SIZE +
				     sizeof(gui_protocol_wire_text_commit), text_bytes)) {
		errno = EPROTO;
		return -1;
	}
	commit->window_id = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE);
	commit->text = bytes + GUI_PROTOCOL_HEADER_SIZE +
		sizeof(gui_protocol_wire_text_commit);
	commit->text_bytes = text_bytes;
	return 0;
}

int gui_protocol_message_length(size_t payload_bytes, uint32_t *length)
{
	if (length == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (payload_bytes > GUI_PROTOCOL_MAX_MESSAGE_SIZE -
	    GUI_PROTOCOL_HEADER_SIZE) {
		errno = EMSGSIZE;
		return -1;
	}
	*length = GUI_PROTOCOL_HEADER_SIZE + (uint32_t)payload_bytes;
	return 0;
}

int gui_protocol_encode_header(void *buffer, size_t buffer_bytes,
			       gui_protocol_type type, size_t payload_bytes)
{
	uint8_t *bytes = buffer;
	uint32_t length;

	if (buffer == NULL || !gui_protocol_type_valid(type)) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_message_length(payload_bytes, &length) < 0)
		return -1;
	if (buffer_bytes < GUI_PROTOCOL_HEADER_SIZE) {
		errno = EMSGSIZE;
		return -1;
	}
	gui_protocol_put_u32(bytes, length);
	gui_protocol_put_u16(bytes + 4, type);
	gui_protocol_put_u16(bytes + 6, 0);
	return 0;
}

int gui_protocol_decode_header(const void *buffer, size_t buffer_bytes,
			       gui_protocol_header *header)
{
	const uint8_t *bytes = buffer;
	uint32_t length;
	uint16_t type;
	uint16_t flags;

	if (buffer == NULL || header == NULL ||
	    buffer_bytes < GUI_PROTOCOL_HEADER_SIZE) {
		errno = EMSGSIZE;
		return -1;
	}
	length = gui_protocol_get_u32(bytes);
	type = gui_protocol_get_u16(bytes + 4);
	flags = gui_protocol_get_u16(bytes + 6);
	if (length < GUI_PROTOCOL_MIN_MESSAGE_SIZE ||
	    length > GUI_PROTOCOL_MAX_MESSAGE_SIZE || flags != 0 ||
	    !gui_protocol_type_valid(type)) {
		errno = EPROTO;
		return -1;
	}
	header->length = length;
	header->type = type;
	return 0;
}

int gui_protocol_encode_hello(void *buffer, size_t buffer_bytes,
			      const gui_protocol_hello *hello)
{
	uint8_t *bytes = buffer;
	uint32_t length;

	if (buffer == NULL || hello == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_message_length(sizeof(gui_protocol_wire_hello), &length) <
	    0 || buffer_bytes < length) {
		errno = EMSGSIZE;
		return -1;
	}
	if (gui_protocol_encode_header(buffer, buffer_bytes, GUI_PROTOCOL_HELLO,
				       sizeof(gui_protocol_wire_hello)) < 0)
		return -1;
	gui_protocol_put_u16(bytes + GUI_PROTOCOL_HEADER_SIZE, hello->major);
	gui_protocol_put_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 2, hello->minor);
	return 0;
}

int gui_protocol_decode_hello(const void *buffer, size_t buffer_bytes,
			      gui_protocol_hello *hello)
{
	const uint8_t *bytes = buffer;
	gui_protocol_header header;

	if (hello == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_decode_header(buffer, buffer_bytes, &header) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_HELLO ||
	    header.length != GUI_PROTOCOL_HEADER_SIZE +
	    sizeof(gui_protocol_wire_hello) || buffer_bytes < header.length) {
		errno = EPROTO;
		return -1;
	}
	hello->major = gui_protocol_get_u16(bytes + GUI_PROTOCOL_HEADER_SIZE);
	hello->minor = gui_protocol_get_u16(bytes + GUI_PROTOCOL_HEADER_SIZE + 2);
	return 0;
}

int gui_protocol_encode_shell_taskbar_state(
	void *buffer, size_t buffer_bytes,
	const gui_protocol_shell_taskbar_state *state)
{
	uint8_t *bytes = buffer;
	uint32_t length;

	if (buffer == NULL || state == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_message_length(
		    sizeof(gui_protocol_wire_shell_taskbar_state), &length) < 0 ||
	    buffer_bytes < length) {
		errno = EMSGSIZE;
		return -1;
	}
	if (gui_protocol_encode_header(
		    buffer, buffer_bytes, GUI_PROTOCOL_SHELL_TASKBAR_STATE,
		    sizeof(gui_protocol_wire_shell_taskbar_state)) < 0)
		return -1;
	gui_protocol_put_u64(bytes + GUI_PROTOCOL_HEADER_SIZE, state->list_seq);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 8, state->page);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 12, state->pages);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 16, state->slot_count);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 20, state->window_count);
	return 0;
}

int gui_protocol_decode_shell_taskbar_state(
	const void *buffer, size_t buffer_bytes,
	gui_protocol_shell_taskbar_state *state)
{
	const uint8_t *bytes = buffer;
	gui_protocol_header header;

	if (state == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_decode_header(buffer, buffer_bytes, &header) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_SHELL_TASKBAR_STATE ||
	    header.length != GUI_PROTOCOL_HEADER_SIZE +
		    sizeof(gui_protocol_wire_shell_taskbar_state) ||
	    buffer_bytes < header.length) {
		errno = EPROTO;
		return -1;
	}
	state->list_seq = gui_protocol_get_u64(bytes + GUI_PROTOCOL_HEADER_SIZE);
	state->page = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 8);
	state->pages = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 12);
	state->slot_count = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 16);
	state->window_count = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 20);
	return 0;
}

int gui_protocol_encode_sync_request(void *buffer, size_t buffer_bytes)
{
	if (buffer == NULL) {
		errno = EINVAL;
		return -1;
	}
	return gui_protocol_encode_header(buffer, buffer_bytes,
					  GUI_PROTOCOL_SYNC_REQUEST, 0);
}

int gui_protocol_decode_sync_request(const void *buffer, size_t buffer_bytes)
{
	gui_protocol_header header;

	if (gui_protocol_decode_header(buffer, buffer_bytes, &header) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_SYNC_REQUEST ||
	    header.length != GUI_PROTOCOL_HEADER_SIZE ||
	    buffer_bytes < header.length) {
		errno = EPROTO;
		return -1;
	}
	return 0;
}

int gui_protocol_encode_sync_reply(void *buffer, size_t buffer_bytes,
				   const gui_protocol_sync_reply *reply)
{
	uint8_t *bytes = buffer;
	uint32_t length;
	const uint32_t allowed_flags = GUI_PROTOCOL_SYNC_FLAG_GRAPHICS |
		GUI_PROTOCOL_SYNC_FLAG_SHELL_READY |
		GUI_PROTOCOL_SYNC_FLAG_TIMED_OUT;

	if (buffer == NULL || reply == NULL || (reply->flags & ~allowed_flags) != 0) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_message_length(sizeof(gui_protocol_wire_sync_reply), &length) <
	    0 || buffer_bytes < length) {
		errno = EMSGSIZE;
		return -1;
	}
	if (gui_protocol_encode_header(buffer, buffer_bytes, GUI_PROTOCOL_SYNC_REPLY,
				       sizeof(gui_protocol_wire_sync_reply)) < 0)
		return -1;
	gui_protocol_put_u64(bytes + GUI_PROTOCOL_HEADER_SIZE, reply->frame_number);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 8, reply->window_count);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 12,
			     reply->focused_window_id);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 16, reply->flags);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 20, reply->taskbar_page);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 24, reply->taskbar_pages);
	gui_protocol_put_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 28,
			     reply->taskbar_slot_count);
	return 0;
}

int gui_protocol_decode_sync_reply(const void *buffer, size_t buffer_bytes,
				   gui_protocol_sync_reply *reply)
{
	const uint8_t *bytes = buffer;
	gui_protocol_header header;
	const uint32_t allowed_flags = GUI_PROTOCOL_SYNC_FLAG_GRAPHICS |
		GUI_PROTOCOL_SYNC_FLAG_SHELL_READY |
		GUI_PROTOCOL_SYNC_FLAG_TIMED_OUT;
	uint32_t flags;

	if (reply == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (gui_protocol_decode_header(buffer, buffer_bytes, &header) < 0)
		return -1;
	if (header.type != GUI_PROTOCOL_SYNC_REPLY ||
	    header.length != GUI_PROTOCOL_HEADER_SIZE +
		    sizeof(gui_protocol_wire_sync_reply) ||
	    buffer_bytes < header.length) {
		errno = EPROTO;
		return -1;
	}
	flags = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 16);
	if ((flags & ~allowed_flags) != 0) {
		errno = EPROTO;
		return -1;
	}
	reply->frame_number = gui_protocol_get_u64(bytes + GUI_PROTOCOL_HEADER_SIZE);
	reply->window_count = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 8);
	reply->focused_window_id =
		gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 12);
	reply->flags = flags;
	reply->taskbar_page = gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 20);
	reply->taskbar_pages =
		gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 24);
	reply->taskbar_slot_count =
		gui_protocol_get_u32(bytes + GUI_PROTOCOL_HEADER_SIZE + 28);
	return 0;
}
