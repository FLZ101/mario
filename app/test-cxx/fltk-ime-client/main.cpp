#include <FL/Fl.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Multiline_Input.H>
#include <FL/Fl_Window.H>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace {

struct Fixture {
	const char *value_path;
	bool failed = false;
};

bool write_value(const char *path, const char *value)
{
	const int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (descriptor < 0)
		return false;

	const char *cursor = value;
	size_t remaining = std::strlen(value);
	while (remaining != 0) {
		const ssize_t count = write(descriptor, cursor, remaining);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			close(descriptor);
			return false;
		}
		cursor += count;
		remaining -= static_cast<size_t>(count);
	}
	return close(descriptor) == 0;
}

void changed(Fl_Widget *widget, void *data)
{
	auto &fixture = *static_cast<Fixture *>(data);
	if (!write_value(fixture.value_path,
			 static_cast<Fl_Input *>(widget)->value()))
		fixture.failed = true;
}

bool touch(const char *path)
{
	const int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	return descriptor >= 0 && close(descriptor) == 0;
}

}

int main(int argc, char **argv)
{
	const bool multiline = argc == 4 && !std::strcmp(argv[1], "--multiline");
	const int argument_index = multiline ? 2 : 1;
	if (argc != argument_index + 2)
		return 2;

	Fixture fixture{argv[argument_index + 1]};
	Fl_Window window{360, 140, "IME input"};
	Fl_Input input{48, 54, 296, 32, "Text:"};
	Fl_Multiline_Input multiline_input{48, 54, 296, 64, "Text:"};
	window.end();
	if (multiline)
		input.hide();
	else
		multiline_input.hide();
	Fl_Input *receiver = multiline ? static_cast<Fl_Input *>(&multiline_input) : &input;
	receiver->when(FL_WHEN_CHANGED);
	receiver->callback(changed, &fixture);
	window.show();
	Fl::focus(receiver);
	Fl::wait();
	if (!touch(argv[argument_index]))
		return 1;

	const int result = Fl::run();
	return result || fixture.failed ? 1 : 0;
}
