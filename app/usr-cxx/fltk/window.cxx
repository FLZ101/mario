#include "window.h"

#include <FL/Fl.H>
#include <FL/Fl_Input_.H>
#include <FL/Fl_Text_Display.H>
#include <FL/Fl_Tooltip.H>
#include <FL/platform.H>
#include <FL/fl_draw.H>
#include <FL/fl_utf8.h>
#include "Fl_Screen_Driver.H"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

extern "C" {
#include <gui/input.h>
#include <gui/protocol.h>
#include <gui/surface_upload.h>
}

extern Fl_Window *fl_xfocus;

namespace mario_fltk {
namespace {

constexpr char socket_path[] = "/tmp/mario-wm.sock";
constexpr uint32_t create_request = 1;

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);

gui_rect unite(gui_rect first, gui_rect second)
{
	if (first.w <= 0 || first.h <= 0)
		return second;
	if (second.w <= 0 || second.h <= 0)
		return first;
	const int left = std::min(first.x, second.x), top = std::min(first.y, second.y);
	return {left, top, std::max(first.x + first.w, second.x + second.w) - left,
		std::max(first.y + first.h, second.y + second.h) - top};
}

int connect_wm()
{
	struct sigaction action{};
	if (sigaction(SIGPIPE, nullptr, &action) == 0 && action.sa_handler == SIG_DFL) {
		action.sa_handler = SIG_IGN;
		sigaction(SIGPIPE, &action, nullptr);
	}
	const int descriptor = socket(AF_UNIX, SOCK_STREAM, 0);
	if (descriptor < 0)
		return -1;
	sockaddr_un address{};
	address.sun_family = AF_UNIX;
	const char *path = std::getenv("MARIO_FLTK_SOCKET");
	if (!path || !*path)
		path = socket_path;
	const auto length = strnlen(path, sizeof(address.sun_path));
	if (length == sizeof(address.sun_path)) {
		close(descriptor);
		return -1;
	}
	std::memcpy(address.sun_path, path, length);
	if (fcntl(descriptor, F_SETFD, FD_CLOEXEC) == 0 &&
	    fcntl(descriptor, F_SETFL, O_NONBLOCK) == 0 &&
	    connect(descriptor, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0)
		return descriptor;
	close(descriptor);
	return -1;
}

struct Message {
	gui_protocol_type type{};
	size_t size = 0;
	std::array<uint8_t, sizeof(gui_protocol_wire_text_commit) +
		GUI_PROTOCOL_MAX_TEXT_COMMIT_BYTES> bytes{};

	template <typename Wire>
	bool payload(Wire &result) const
	{
		if (size != sizeof(Wire))
			return false;
		std::memcpy(&result, bytes.data(), size);
		return true;
	}
};

int event_state(uint32_t modifiers, uint8_t buttons)
{
	return ((modifiers & GUI_MOD_SHIFT) ? FL_SHIFT : 0) |
	       ((modifiers & GUI_MOD_CTRL) ? FL_CTRL : 0) |
	       ((modifiers & GUI_MOD_ALT) ? FL_ALT : 0) |
	       ((modifiers & GUI_MOD_SUPER) ? FL_META : 0) |
	       ((modifiers & GUI_MOD_CAPS_LOCK) ? FL_CAPS_LOCK : 0) |
	       ((buttons & 1) ? FL_BUTTON1 : 0) |
	       ((buttons & 2) ? FL_BUTTON3 : 0) |
	       ((buttons & 4) ? FL_BUTTON2 : 0);
}

int event_key(uint32_t keysym)
{
	switch (keysym) {
	case GUI_KEYSYM_ESCAPE: return FL_Escape;
	case GUI_KEYSYM_BACKSPACE: return FL_BackSpace;
	case GUI_KEYSYM_LEFT: return FL_Left;
	case GUI_KEYSYM_RIGHT: return FL_Right;
	case GUI_KEYSYM_UP: return FL_Up;
	case GUI_KEYSYM_DOWN: return FL_Down;
	case GUI_KEYSYM_HOME: return FL_Home;
	case GUI_KEYSYM_END: return FL_End;
	case GUI_KEYSYM_PAGE_UP: return FL_Page_Up;
	case GUI_KEYSYM_PAGE_DOWN: return FL_Page_Down;
	case GUI_KEYSYM_INSERT: return FL_Insert;
	case GUI_KEYSYM_DELETE: return FL_Delete;
	case GUI_KEYSYM_SHIFT: return FL_Shift_L;
	case GUI_KEYSYM_CTRL: return FL_Control_L;
	case GUI_KEYSYM_ALT: return FL_Alt_L;
	case GUI_KEYSYM_SUPER: return FL_Meta_L;
	case '\t': return FL_Tab;
	case '\n': return FL_Enter;
	default: break;
	}
	if (keysym >= 'A' && keysym <= 'Z')
		return keysym - 'A' + 'a';
	constexpr char shifted[] = "!@#$%^&*()_+{}:\"~|<>?";
	constexpr char plain[] = "1234567890-=[];'`\\,./";
	if (keysym >= ' ' && keysym <= '~') {
		const char *match = std::strchr(shifted, keysym);
		if (match)
			return plain[match - shifted];
	}
	return keysym < GUI_KEYSYM_SPECIAL_BASE ? keysym : 0;
}

bool input_cursor_bounds(Fl_Window *window, gui_rect surface, gui_rect &bounds)
{
	Fl_Widget *focus = Fl::focus();
	int cursor_x;
	int cursor_y;
	int cursor_height;

	if (focus == nullptr || !window->contains(focus) || surface.w <= 0 || surface.h <= 0)
		return false;
	if (auto *input = dynamic_cast<Fl_Input_ *>(focus)) {
		if (!input->ime_cursor_position(cursor_x, cursor_y, cursor_height))
			return false;
	} else if (auto *display = dynamic_cast<Fl_Text_Display *>(focus)) {
		if (!display->position_to_xy(display->insert_position(), &cursor_x, &cursor_y))
			return false;
		cursor_height = display->textsize();
	} else {
		return false;
	}
	cursor_x = std::clamp(cursor_x, 0, surface.w - 1);
	cursor_y = std::clamp(cursor_y, 0, surface.h - 1);
	cursor_height = std::clamp(cursor_height, 1, surface.h - cursor_y);
	bounds = {cursor_x, cursor_y, std::min(2, surface.w - cursor_x), cursor_height};
	return true;
}

class Event_Text {
	char text_[5]{};
	char *previous_ = Fl::e_text;
	int length_ = Fl::e_length;

public:
	explicit Event_Text(uint32_t keysym)
	{
		Fl::e_length = keysym >= ' ' && keysym != 127 && keysym < GUI_KEYSYM_SPECIAL_BASE &&
			       (keysym < 0xd800 || keysym > 0xdfff) ? fl_utf8encode(keysym, text_) : 0;
		Fl::e_text = text_;
	}
	~Event_Text()
	{
		Fl::e_text = previous_;
		Fl::e_length = length_;
	}
};

}

class Window_Peer : public std::enable_shared_from_this<Window_Peer> {
public:
	explicit Window_Peer(Window_Driver &driver) : driver_(&driver) {}
	~Window_Peer() { disconnect(); }

	bool start(int width, int height, const char *name)
	{
		if (width <= 0 || height <= 0 || !input_ || (fd_ = connect_wm()) < 0)
			return false;
		// AF_UNIX sockets default to one page; expand SO_SNDBUF after connect()
		// so 16 KiB batch upload chunks do not fragment across 4 KiB writes.
		const int send_buffer = GUI_SURFACE_UPLOAD_BATCH_BYTES;
		batch_ = setsockopt(fd_, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) == 0;
		width_ = width;
		height_ = height;
		title(name);
		Fl::add_timeout(5, startup_timeout, this);
		// Send the initial handshake burst immediately instead of waiting for poll().
		flush_output();
		return fd_ >= 0;
	}

	void disconnect()
	{
		driver_ = nullptr;
		Fl::remove_timeout(startup_timeout, this);
		Fl::remove_timeout(continue_input, this);
		Fl::remove_timeout(retry_upload, this);
		if (fd_ >= 0) {
			Fl::remove_fd(fd_);
			close(fd_);
			fd_ = -1;
		}
	}

	void title(const char *name)
	{
		title_.assign(name ? name : "", name ? strnlen(name, GUI_PROTOCOL_MAX_TITLE_BYTES) : 0);
		title_pending_ = true;
		watch();
	}

	void move(int x, int y)
	{
		move_ = {0, x, y};
		move_pending_ = true;
		watch();
	}

	void resize(int width, int height)
	{
		if (width <= 0 || height <= 0)
			return;
		width_ = width;
		height_ = height;
		resize_pending_ = true;
		watch();
	}

	void text_cursor(bool valid, gui_rect bounds)
	{
		if (!text_cursor_capable_ ||
		    (valid == text_cursor_valid_ && (!valid ||
		     (bounds.x == text_cursor_bounds_.x && bounds.y == text_cursor_bounds_.y &&
		      bounds.w == text_cursor_bounds_.w && bounds.h == text_cursor_bounds_.h))))
			return;
		text_cursor_valid_ = valid;
		text_cursor_bounds_ = valid ? bounds : gui_rect{};
		text_cursor_pending_ = true;
		watch();
	}

	gui_surface *pixels() const { return pixels_.get(); }
	uint32_t id() const { return id_; }
	gui_rect entire_surface() const { return {0, 0, pixels_->width, pixels_->height}; }

	void changed(gui_rect rectangle)
	{
		dirty_ = unite(dirty_, rectangle);
		watch();
	}

	void flush_output()
	{
		if (fd_ < 0)
			return;
		// Keep the peer alive across fail()/disconnect() on write error.
		auto self = shared_from_this();
		if (!self->write_messages())
			self->fail();
		self->watch();
	}

private:
	enum class Startup { hello, capabilities, create, wait, ready };
	Window_Driver *driver_;
	int fd_ = -1;
	int fd_events_ = 0;
	Startup startup_ = Startup::hello;
	std::unique_ptr<gui_protocol_input, decltype(&gui_protocol_input_destroy)>
		input_{gui_protocol_input_create(), gui_protocol_input_destroy};
	std::array<Message, 8> incoming_{};
	size_t incoming_next_ = 0, incoming_count_ = 0;
	bool bad_input_ = false;
	uint8_t buttons_ = 0, suppressed_buttons_ = 0;
	int click_x_ = 0, click_y_ = 0, click_button_ = 0, clicks_ = 0;
	timespec click_time_{};
	bool click_valid_ = false;
	uint32_t id_ = 0;
	uint64_t configure_ = 0, serial_ = 0, base_ = 0;
	int width_ = 0, height_ = 0;
	std::string title_;
	gui_protocol_wire_window_move move_{};
	bool title_pending_ = false, move_pending_ = false, resize_pending_ = false;
	bool batch_ = false, patch_ = false, retry_ = false, button_changes_ = false;
	bool text_commit_ = false, text_cursor_capable_ = false;
	bool text_cursor_pending_ = false, text_cursor_valid_ = false;
	unsigned failures_ = 0;
	gui_rect dirty_{}, text_cursor_bounds_{};
	Pixels pixels_, snapshot_;
	gui_surface_upload upload_{};

	bool can_upload() const
	{
		return pixels_ && dirty_.w > 0 && dirty_.h > 0 &&
		       !retry_ && gui_surface_upload_ready(&upload_);
	}

	void watch()
	{
		if (fd_ < 0)
			return;
		const bool writing = startup_ < Startup::wait || gui_surface_upload_writable(&upload_) ||
			(startup_ == Startup::ready && (title_pending_ || move_pending_ ||
			 resize_pending_ || text_cursor_pending_ || can_upload()));
		const int events = FL_READ | FL_EXCEPT | (writing ? FL_WRITE : 0);
		if (events != fd_events_) {
			Fl::remove_fd(fd_);
			Fl::add_fd(fd_, events, fd_callback, this);
			fd_events_ = events;
		}
	}

	static void fd_callback(int, void *context)
	{
		auto peer = static_cast<Window_Peer *>(context)->shared_from_this();
		if (!peer->read_messages() || (peer->fd_ >= 0 && !peer->write_messages()))
			peer->fail();
		peer->watch();
	}

	static void startup_timeout(void *context)
	{
		auto peer = static_cast<Window_Peer *>(context)->shared_from_this();
		peer->fail();
	}

	static void continue_input(void *context) { fd_callback(-1, context); }

	static void retry_upload(void *context)
	{
		auto peer = static_cast<Window_Peer *>(context)->shared_from_this();
		peer->retry_ = false;
		peer->flush_output();
	}

	void fail()
	{
		auto *driver = driver_;
		disconnect();
		if (driver)
			driver->disconnected();
	}

	template <typename Wire>
	bool queue(gui_protocol_type type, const Wire &payload)
	{
		return gui_surface_upload_control(&upload_, type, &payload, sizeof(payload)) == 0;
	}

	template <typename Wire>
	bool queue_title(gui_protocol_type type, const Wire &payload)
	{
		std::array<uint8_t, sizeof(Wire) + GUI_PROTOCOL_MAX_TITLE_BYTES> bytes;
		std::memcpy(bytes.data(), &payload, sizeof(payload));
		std::memcpy(bytes.data() + sizeof(payload), title_.data(), title_.size());
		return gui_surface_upload_control(&upload_, type, bytes.data(), sizeof(payload) + title_.size()) == 0;
	}

	bool prepare_output()
	{
		if (upload_.frame_bytes)
			return true;
		switch (startup_) {
		case Startup::hello:
			startup_ = Startup::capabilities;
			return queue(GUI_PROTOCOL_HELLO,
				     gui_protocol_wire_hello{GUI_PROTOCOL_VERSION_MAJOR, GUI_PROTOCOL_VERSION_MINOR});
		case Startup::capabilities:
			startup_ = Startup::create;
			return queue(GUI_PROTOCOL_CAPABILITIES,
				     gui_protocol_wire_capabilities{GUI_PROTOCOL_CAP_SURFACE_PATCH |
								    GUI_PROTOCOL_CAP_BUTTON_CHANGES |
								    GUI_PROTOCOL_CAP_TEXT_COMMIT |
								    GUI_PROTOCOL_CAP_TEXT_CURSOR});
		case Startup::create:
			startup_ = Startup::wait;
			resize_pending_ = title_pending_ = false;
			return queue_title(GUI_PROTOCOL_WINDOW_CREATE,
				gui_protocol_wire_window_create{create_request, uint32_t(width_),
					uint32_t(height_), uint16_t(title_.size()), 0});
		case Startup::wait:
			return true;
		case Startup::ready:
			break;
		}
		if (move_pending_) {
			move_pending_ = false;
			move_.window_id_le = id_;
			return queue(GUI_PROTOCOL_WINDOW_MOVE, move_);
		}
		if (resize_pending_) {
			resize_pending_ = false;
			return queue(GUI_PROTOCOL_WINDOW_RESIZE,
				     gui_protocol_wire_window_resize{id_, uint32_t(width_), uint32_t(height_)});
		}
		if (title_pending_) {
			title_pending_ = false;
			return queue_title(GUI_PROTOCOL_WINDOW_SET_TITLE,
				gui_protocol_wire_window_set_title{id_, uint16_t(title_.size()), 0});
		}
		if (text_cursor_pending_) {
			text_cursor_pending_ = false;
			return queue(GUI_PROTOCOL_WINDOW_TEXT_CURSOR,
				gui_protocol_wire_window_text_cursor{id_, text_cursor_bounds_.x,
					text_cursor_bounds_.y, uint32_t(text_cursor_bounds_.w),
					uint32_t(text_cursor_bounds_.h)});
		}
		if (!can_upload())
			return true;
		const auto full = entire_surface();
		const gui_rect area = patch_ && base_ ? dirty_ : full;
		const bool use_patch = area.w != full.w || area.h != full.h;
		snapshot_ = make_pixels(full.w, full.h);
		if (!snapshot_)
			return false;
		gui_blit(snapshot_.get(), area.x, area.y, pixels_.get(), &area);
		driver_->composite_popups(snapshot_.get(), area);
		dirty_ = {};
		return gui_surface_upload_start(&upload_, id_, configure_, base_, ++serial_,
						snapshot_.get(), area, use_patch) == 0;
	}

	bool write_messages()
	{
		// Drain back-to-back startup/control frames or start a follow-up patch
		// dirtied during an upload without waiting for another poll() wakeup.
		for (unsigned pass = 0; pass < 4; ++pass) {
			if (!prepare_output() || gui_surface_upload_write(&upload_, write_socket, this) < 0)
				return false;
			if (upload_.completed) {
				if (!retry_ && upload_.completed_configure == configure_)
					base_ = upload_.completed_serial;
				upload_.completed = 0;
			}
			if (!upload_.active)
				snapshot_.reset();
			if (upload_.frame_bytes || !(startup_ < Startup::wait ||
			    (startup_ == Startup::ready &&
			     (move_pending_ || resize_pending_ || title_pending_ || can_upload()))))
				break;
		}
		return true;
	}

	static ssize_t write_socket(void *context, const void *data, size_t length)
	{
		return write(static_cast<Window_Peer *>(context)->fd_, data, length);
	}

	bool read_messages()
	{
		Fl::remove_timeout(continue_input, this);
		for (int batch = 0; batch < 4 && fd_ >= 0; ++batch) {
			for (size_t budget = 0; budget < incoming_.size() &&
			     incoming_next_ < incoming_count_ && fd_ >= 0; ++budget) {
				const Message entry = incoming_[incoming_next_++];
				if (incoming_next_ < incoming_count_ || gui_protocol_input_pending(input_.get()))
					Fl::add_timeout(.001, continue_input, this);
				if (!message(entry))
					return false;
				Fl::remove_timeout(continue_input, this);
			}
			if (fd_ < 0)
				return true;
			if (incoming_next_ < incoming_count_)
				continue;
			incoming_count_ = incoming_next_ = 0;
			const int drained = gui_protocol_input_drain(input_.get(), collect_message, this);
			if (drained < 0 || bad_input_)
				return false;
			if (drained)
				continue;
			uint8_t bytes[512];
			const auto count = read(fd_, bytes, sizeof(bytes));
			if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
				return true;
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0 || gui_protocol_input_append(input_.get(), bytes, count) < 0)
				return false;
		}
		if (fd_ >= 0)
			Fl::add_timeout(.001, continue_input, this);
		return true;
	}

	static void collect_message(void *context, const gui_protocol_header *header,
				    const void *payload, size_t size)
	{
		auto &peer = *static_cast<Window_Peer *>(context);
		if (peer.incoming_count_ == peer.incoming_.size() ||
		    size > peer.incoming_[0].bytes.size()) {
			peer.bad_input_ = true;
			return;
		}
		auto &entry = peer.incoming_[peer.incoming_count_++];
		entry.type = header->type;
		entry.size = size;
		std::memcpy(entry.bytes.data(), payload, size);
	}

	bool apply_configure(uint64_t serial, uint32_t width, uint32_t height)
	{
		if (serial <= configure_)
			return true;
		if (!width || !height || width > INT32_MAX || height > INT32_MAX)
			return false;
		gui_surface_upload_cancel(&upload_, false);
		pixels_.reset();
		pixels_ = make_pixels(width, height);
		if (!pixels_)
			return false;
		configure_ = serial;
		base_ = 0;
		failures_ = 0;
		dirty_ = {};
		driver_->configured(id_, width, height);
		return true;
	}

	bool recover(const Message &entry)
	{
		gui_protocol_wire_error error{};
		if (!entry.payload(error))
			return false;
		switch (error.failed_type_le) {
		case GUI_PROTOCOL_SURFACE_CANCEL:
		case GUI_PROTOCOL_WINDOW_MOVE:
		case GUI_PROTOCOL_WINDOW_RESIZE:
			return true;
		case GUI_PROTOCOL_SURFACE_DATA:
			if (gui_surface_upload_data_error(&upload_) < 0)
				return false;
			[[fallthrough]];
		case GUI_PROTOCOL_SURFACE_BEGIN:
		case GUI_PROTOCOL_SURFACE_PATCH_BEGIN:
		case GUI_PROTOCOL_SURFACE_COMMIT:
			if (!pixels_ || ++failures_ > 16)
				return false;
			gui_surface_upload_cancel(&upload_, patch_);
			base_ = 0;
			dirty_ = entire_surface();
			if (!retry_) {
				retry_ = true;
				Fl::add_timeout(.1, retry_upload, this);
			}
			return true;
		default:
			return false;
		}
	}

	void reset_pointer()
	{
		auto *window = driver_->pWindow;
		suppressed_buttons_ |= buttons_;
		buttons_ = 0;
		click_button_ = clicks_ = 0;
		click_valid_ = false;
		Fl::e_state &= ~(FL_BUTTONS | FL_SHIFT | FL_CTRL | FL_ALT | FL_META);
		Fl::e_is_click = Fl::e_clicks = 0;
		if (window->contains(Fl::pushed())) {
			const int old_x = Fl::e_x, old_y = Fl::e_y;
			Fl::e_x = Fl::e_y = -32768;
			Fl::handle(FL_DRAG, window);
			Fl::e_x = old_x;
			Fl::e_y = old_y;
			if (driver_ && window->contains(Fl::pushed()))
				Fl::pushed(nullptr);
		}
	}

	void click_position(int button)
	{
		const bool near = std::abs(int64_t(Fl::e_x) - click_x_) <= 4 &&
				  std::abs(int64_t(Fl::e_y) - click_y_) <= 4;
		if (!button) {
			click_valid_ &= near;
			return;
		}
		timespec now{};
		clock_gettime(CLOCK_MONOTONIC, &now);
		const auto elapsed = int64_t(now.tv_sec - click_time_.tv_sec) * 1000000000 +
				     now.tv_nsec - click_time_.tv_nsec;
		clicks_ = click_valid_ && near && button == click_button_ && elapsed <= 400000000 ?
			  clicks_ + 1 : 0;
		click_x_ = Fl::e_x;
		click_y_ = Fl::e_y;
		click_button_ = button;
		click_time_ = now;
		click_valid_ = true;
	}

	void input_event(const gui_protocol_wire_input_event &event)
	{
		auto *window = driver_->pWindow;
		Fl::e_x = event.x_le;
		Fl::e_y = event.y_le;
		Fl::e_x_root = window->x() + Fl::e_x;
		Fl::e_y_root = window->y() + Fl::e_y;
		Fl::e_dx = Fl::e_dy = 0;
		Event_Text text(event.event_type_le == GUI_INPUT_EVENT_KEY ? event.keysym_le : 0);
		if (event.event_type_le == GUI_INPUT_EVENT_KEY) {
			Fl::e_keysym = Fl::e_original_keysym = event_key(event.keysym_le);
			Fl::e_state = event_state(event.modifiers_le, buttons_);
			if (Fl::e_keysym)
				Fl::handle(FL_KEYBOARD, window);
			return;
		}
		if (event.event_type_le != GUI_INPUT_EVENT_MOUSE)
			return;
		if (event.wheel) {
			Fl::e_keysym = Fl::e_original_keysym = 0;
			Fl::e_state = event_state(event.modifiers_le, buttons_);
			Fl::e_dy = event.wheel;
			Fl::handle(FL_MOUSEWHEEL, window);
			return;
		}
		suppressed_buttons_ &= event.buttons;
		const uint8_t buttons = event.buttons & 7 & (button_changes_ ?
			(buttons_ | event.button_changes) : ~suppressed_buttons_);
		const unsigned changes = buttons_ ^ buttons;
		Fl::e_state = event_state(event.modifiers_le, buttons);
		click_position(0);
		if (!changes) {
			Fl::e_keysym = Fl::e_original_keysym = buttons ? FL_Button + click_button_ : 0;
			Fl::e_is_click = click_valid_;
			Fl::e_clicks = clicks_;
			Fl::handle(FL_MOVE, window);
			return;
		}
		buttons_ = buttons;
		constexpr int mapping[] = {FL_LEFT_MOUSE, FL_RIGHT_MOUSE, FL_MIDDLE_MOUSE};
		for (unsigned bit = 0; bit < 3 && driver_; ++bit) {
			if (!(changes & (1U << bit)))
				continue;
			const bool pressed = buttons & (1U << bit);
			if (pressed)
				click_position(mapping[bit]);
			Fl::e_keysym = Fl::e_original_keysym = FL_Button + mapping[bit];
			Fl::e_is_click = click_valid_;
			Fl::e_clicks = clicks_;
			Fl::handle(pressed ? FL_PUSH : FL_RELEASE, window);
		}
	}

	bool text_commit(const Message &entry)
	{
		gui_protocol_wire_text_commit wire{};
		Fl_Widget *receiver;
		char *previous_text;
		int previous_length;
		int previous_event;
		const char *previous_type;

		if (!text_commit_ || !id_ || entry.size < sizeof(wire))
			return false;
		std::memcpy(&wire, entry.bytes.data(), sizeof(wire));
		if (wire.window_id_le != id_ || wire.reserved_le != 0 ||
		    wire.text_bytes_le != entry.size - sizeof(wire) ||
		    !gui_protocol_text_valid(entry.bytes.data() + sizeof(wire),
					     wire.text_bytes_le))
			return false;
		receiver = Fl::focus();
		if (!receiver || !driver_->pWindow->contains(receiver))
			return true;
		previous_text = Fl::e_text;
		previous_length = Fl::e_length;
		previous_event = Fl::e_number;
		previous_type = Fl::e_clipboard_type;
		Fl::e_clipboard_type = Fl::clipboard_plain_text;
		Fl::e_text = const_cast<char *>(reinterpret_cast<const char *>(
			entry.bytes.data() + sizeof(wire)));
		Fl::e_length = wire.text_bytes_le;
		receiver->handle(Fl::e_number = FL_PASTE);
		Fl::e_number = previous_event;
		Fl::e_text = previous_text;
		Fl::e_length = previous_length;
		Fl::e_clipboard_type = previous_type;
		return true;
	}

	bool message(const Message &entry)
	{
		switch (entry.type) {
		case GUI_PROTOCOL_HELLO_REPLY: {
			gui_protocol_wire_hello reply{};
			return entry.payload(reply) && reply.major_le == GUI_PROTOCOL_VERSION_MAJOR;
		}
		case GUI_PROTOCOL_CAPABILITIES_REPLY: {
			gui_protocol_wire_capabilities reply{};
			if (!entry.payload(reply))
				return false;
			patch_ = (reply.capabilities_le & GUI_PROTOCOL_CAP_SURFACE_PATCH) != 0;
			button_changes_ = (reply.capabilities_le & GUI_PROTOCOL_CAP_BUTTON_CHANGES) != 0;
			text_commit_ = (reply.capabilities_le & GUI_PROTOCOL_CAP_TEXT_COMMIT) != 0;
			text_cursor_capable_ =
				(reply.capabilities_le & GUI_PROTOCOL_CAP_TEXT_CURSOR) != 0;
			// Enable 16 KiB/64 KiB batching only when the expanded send buffer is active.
			upload_.batch = patch_ && batch_;
			return true;
		}
		case GUI_PROTOCOL_WINDOW_CREATE_REPLY: {
			gui_protocol_wire_window_create_reply reply{};
			if (!entry.payload(reply) || reply.request_id_le != create_request ||
			    !reply.window_id_le || !reply.configure_serial_le || startup_ != Startup::wait)
				return false;
			id_ = reply.window_id_le;
			startup_ = Startup::ready;
			Fl::remove_timeout(startup_timeout, this);
			return apply_configure(reply.configure_serial_le, reply.width_le, reply.height_le);
		}
		case GUI_PROTOCOL_WINDOW_CONFIGURE: {
			gui_protocol_wire_window_configure reply{};
			return entry.payload(reply) && id_ && id_ == reply.window_id_le &&
			       apply_configure(reply.configure_serial_le, reply.width_le, reply.height_le);
		}
		case GUI_PROTOCOL_SURFACE_DATA_REPLY:
			return gui_surface_upload_reply(&upload_, entry.bytes.data(), entry.size) == 0;
		case GUI_PROTOCOL_ERROR:
			return recover(entry);
		case GUI_PROTOCOL_INPUT_EVENT: {
			gui_protocol_wire_input_event event{};
			if (!entry.payload(event) || !id_ || id_ != event.window_id_le)
				return false;
			input_event(event);
			return true;
		}
		case GUI_PROTOCOL_TEXT_COMMIT:
			return text_commit(entry);
		case GUI_PROTOCOL_INPUT_RESET:
			if (entry.size)
				return false;
			reset_pointer();
			return true;
		case GUI_PROTOCOL_WINDOW_FOCUS: {
			gui_protocol_wire_window_focus event{};
			if (!entry.payload(event) || !id_ || id_ != event.window_id_le)
				return false;
			if (!event.focused_le) {
				driver_->cancel_menu();
				if (!driver_)
					return true;
				if (auto *tooltip = Fl_Tooltip::current_window(); tooltip && tooltip->shown() &&
				    static_cast<Window_Driver *>(Window_Driver::driver(tooltip))->popup_owner_ == driver_)
					Fl_Tooltip::enter(nullptr);
				if (!driver_)
					return true;
				reset_pointer();
				if (!driver_)
					return true;
				if (Fl::grab() == driver_->pWindow)
					Fl::grab(nullptr);
			}
			if (driver_ && (event.focused_le || fl_xfocus == driver_->pWindow))
				Fl::handle(event.focused_le ? FL_FOCUS : FL_UNFOCUS, driver_->pWindow);
			return true;
		}
		case GUI_PROTOCOL_WINDOW_CLOSE_REQUEST: {
			gui_protocol_wire_window_id reply{};
			if (!entry.payload(reply) || !id_ || id_ != reply.window_id_le)
				return false;
			driver_->close_requested();
			return true;
		}
		default:
			return true;
		}
	}
};

Window_Driver::Window_Driver(Fl_Window *window) : Fl_Window_Driver(window) {}

Window_Driver::~Window_Driver()
{
	if (peer_)
		peer_->disconnect();
}

void Window_Driver::show()
{
	if (shown())
		return;
	// Fl_TooltipBox calls set_tooltip_window(), which clears MENU_WINDOW while
	// keeping POPUP set; composite both menus and tooltips into the owner surface
	// instead of creating a framed top-level mario-wm window.
	if (popup_window() || pWindow->menu_window() || pWindow->tooltip_window()) {
		auto *owner = find_popup_owner();
		if (!owner || !owner->shown())
			return;
		popup_pixels_ = make_pixels(w(), h());
		if (!popup_pixels_)
			return;
		popup_owner_ = static_cast<Window_Driver *>(driver(owner));
		int popup_x = x(), popup_y = y();
		clamp_popup_bounds(*popup_owner_, popup_x, popup_y, w(), h());
		if (popup_x != x() || popup_y != y())
			pWindow->Fl_Group::resize(popup_x, popup_y, w(), h());
		popup_owner_->popups_.push_back(this);
	} else {
		auto peer = std::make_shared<Window_Peer>(*this);
		if (!peer->start(w(), h(), pWindow->label())) {
			Fl::error("FLTK: could not connect a window to mario-wm");
			return;
		}
		peer_ = std::move(peer);
		if (force_position())
			peer_->move(x(), y());
	}
	if (!fl_graphics_driver)
		Fl_Display_Device::display_device()->set_current();
	auto *record = new Fl_X{0, pWindow, nullptr, Fl_X::first};
	Fl_X::first = record;
	flx(record);
	wait_for_expose_value = !popup_owner_;
	if (pWindow->modal() && !popup_owner_)
		Fl::modal_ = pWindow;
	pWindow->set_visible();
	Fl::handle(FL_SHOW, pWindow);
	if (popup_owner_)
		pWindow->redraw();
}

void Window_Driver::hide()
{
	auto *record = Fl_X::flx(pWindow);
	if (!popups_.empty()) {
		cancel_menu();
		while (!popups_.empty())
			popups_.back()->hide();
	}
	if (popup_owner_) {
		auto &popups = popup_owner_->popups_;
		popups.erase(std::remove(popups.begin(), popups.end(), this), popups.end());
		popup_owner_->damage_popups();
		popup_owner_ = nullptr;
		popup_pixels_.reset();
	}
	if (peer_)
		peer_->disconnect();
	peer_.reset();
	if (Fl_Window::current() == pWindow) {
		static_cast<Graphics_Driver &>(Fl_Graphics_Driver::default_driver()).target(nullptr);
		current(nullptr);
		fl_window = 0;
	}
	if (!hide_common()) {
		Fl_Graphics_Driver::default_driver().XDestroyRegion(record->region);
		delete record;
	}
}

void Window_Driver::label(const char *name, const char *)
{
	if (peer_)
		peer_->title(name);
}

void Window_Driver::make_current()
{
	Fl_Display_Device::display_device()->set_current();
	auto &graphics = static_cast<Graphics_Driver &>(Fl_Graphics_Driver::default_driver());
	graphics.target(peer_ ? peer_->pixels() : popup_pixels_.get());
	graphics.set_origin(0, 0);
	fl_clip_region(nullptr);
	fl_window = os_id();
}

void Window_Driver::flush()
{
	if (popup_owner_) {
		pWindow->Fl_Window::flush();
		popup_owner_->damage_popups();
		return;
	}
	if (!peer_ || !peer_->pixels())
		return;
	const auto *region = static_cast<const gui_rect *>(Fl_X::flx(pWindow)->region);
	auto damage = peer_->entire_surface();
	if (region) {
		const int left = std::clamp(region->x, 0, damage.w);
		const int top = std::clamp(region->y, 0, damage.h);
		const int right = std::clamp<int64_t>(int64_t(region->x) + region->w, left, damage.w);
		const int bottom = std::clamp<int64_t>(int64_t(region->y) + region->h, top, damage.h);
		damage = {left, top, right - left, bottom - top};
	}
	pWindow->Fl_Window::flush();
	gui_rect text_cursor{};
	const bool text_cursor_valid = input_cursor_bounds(pWindow, peer_->entire_surface(),
		text_cursor);
	peer_->text_cursor(text_cursor_valid, text_cursor);
	peer_->changed(damage);
	// Push freshly drawn damage onto the nonblocking socket before sleeping in wait().
	peer_->flush_output();
}

void Window_Driver::resize(int position_x, int position_y, int width, int height)
{
	if (popup_owner_) {
		if (w() != width || h() != height) {
			auto pixels = make_pixels(width, height);
			if (!pixels)
				return;
			popup_pixels_ = std::move(pixels);
		}
		clamp_popup_bounds(*popup_owner_, position_x, position_y, width, height);
		pWindow->Fl_Group::resize(position_x, position_y, width, height);
		pWindow->redraw();
		popup_owner_->damage_popups();
		return;
	}
	if (!peer_) {
		pWindow->Fl_Group::resize(position_x, position_y, width, height);
		return;
	}
	if (position_x != x() || position_y != y()) {
		peer_->move(position_x, position_y);
		x(position_x);
		y(position_y);
	}
	if (width != w() || height != h())
		peer_->resize(width, height);
}

fl_uintptr_t Window_Driver::os_id() { return peer_ ? peer_->id() : 0; }

void Window_Driver::menu_window_area(int &left, int &top, int &width, int &height, int screen)
{
	if (auto *owner = find_popup_owner()) {
		left = owner->x();
		top = owner->y();
		width = owner->w();
		height = owner->h();
	} else {
		Fl_Window_Driver::menu_window_area(left, top, width, height, screen);
	}
}

Fl_Window *Window_Driver::find_popup_owner() const
{
	if (pWindow->menu_window())
		if (auto *owner = menu_parent())
			return owner;
	Fl_Widget *target = nullptr;
	if (pWindow->user_data() == &Fl_Screen_Driver::transient_scale_display &&
	    Fl_Screen_Driver::transient_scale_parent)
		target = Fl_Screen_Driver::transient_scale_parent;
	if (!target && pWindow->tooltip_window())
		target = Fl_Tooltip::current();
	if (!target)
		target = menu_parent();
	if (!target)
		target = Fl::belowmouse();
	if (!target)
		target = fl_xfocus;
	auto *owner = target ? target->top_window() : Fl::first_window();
	while (owner && (driver(owner)->popup_window() || owner->menu_window() || owner->tooltip_window()))
		owner = Fl::next_window(owner);
	return owner;
}

void Window_Driver::clamp_popup_bounds(const Window_Driver &owner, int &position_x, int &position_y,
				       int width, int height) const
{
	if (!pWindow->tooltip_window())
		return;
	if (pWindow->user_data() == &Fl_Screen_Driver::transient_scale_display) {
		position_x = owner.x() + std::max(0, (owner.w() - width) / 2);
		position_y = owner.y() + std::max(0, (owner.h() - height) / 2);
		return;
	}
	// Popups are composited into the owner window's surface, so clamp tooltip
	// coordinates to the owner client rectangle instead of full screen bounds;
	// flip above the hovered control when the tooltip would clip at the bottom.
	if (position_x + width > owner.x() + owner.w())
		position_x = owner.x() + owner.w() - width;
	if (position_x < owner.x())
		position_x = owner.x();
	if (position_y + height > owner.y() + owner.h()) {
		if (auto *target = Fl_Tooltip::current(); target && target->top_window() == owner.pWindow) {
			int offset_x = 0, offset_y = 0;
			target->top_window_offset(offset_x, offset_y);
			const int above = target->h() > 30 ? Fl::event_y_root() - 10 - height :
				owner.y() + offset_y - 2 - height;
			if (above >= owner.y())
				position_y = above;
			else
				position_y = owner.y() + owner.h() - height;
		} else {
			position_y = owner.y() + owner.h() - height;
		}
	}
	if (position_y < owner.y())
		position_y = owner.y();
}

void Window_Driver::composite_popups(gui_surface *surface, const gui_rect &damage)
{
	for (auto *popup : popups_) {
		const int left = popup->x() - x(), top = popup->y() - y();
		const int overlap_left = std::max(left, damage.x);
		const int overlap_top = std::max(top, damage.y);
		const int right = std::min(left + popup->w(), damage.x + damage.w);
		const int bottom = std::min(top + popup->h(), damage.y + damage.h);
		if (right <= overlap_left || bottom <= overlap_top)
			continue;
		const gui_rect source = {overlap_left - left, overlap_top - top,
			right - overlap_left, bottom - overlap_top};
		gui_blit(surface, overlap_left, overlap_top, popup->popup_pixels_.get(), &source);
	}
}

void Window_Driver::damage_popups()
{
	if (peer_ && peer_->pixels()) {
		peer_->changed(peer_->entire_surface());
		peer_->flush_output();
	}
}

void Window_Driver::cancel_menu()
{
	if (!Fl::grab() || !Fl::grab()->menu_window() || menu_parent() != pWindow)
		return;
	const int old_key = Fl::e_keysym;
	Event_Text text(0);
	Fl::e_keysym = FL_Escape;
	Fl::handle(FL_KEYBOARD, pWindow);
	Fl::e_keysym = old_key;
}

void Window_Driver::configured(uint32_t window_id, int width, int height)
{
	Fl_X::flx(pWindow)->xid = window_id;
	wait_for_expose_value = 0;
	pWindow->Fl_Group::resize(x(), y(), width, height);
	pWindow->redraw();
}

void Window_Driver::close_requested() { Fl::handle(FL_CLOSE, pWindow); }

void Window_Driver::disconnected()
{
	Fl::error("FLTK: mario-wm disconnected");
	hide();
}

}
