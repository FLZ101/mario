#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static struct timespec deadline;

static int before_deadline(void)
{
	struct timespec now;

	assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
	return now.tv_sec < deadline.tv_sec ||
		(now.tv_sec == deadline.tv_sec && now.tv_nsec < deadline.tv_nsec);
}

static void poll_pause(void)
{
	assert(before_deadline());
	assert(usleep(1000) == 0);
}

static char process_state(pid_t pid)
{
	char path[64];
	char line[256];
	char *end;
	FILE *process;
	char state;

	assert(snprintf(path, sizeof(path), "/proc/%d/stat", pid) < (int)sizeof(path));
	process = fopen(path, "r");
	assert(process != NULL);
	assert(fgets(line, sizeof(line), process) != NULL);
	assert(fclose(process) == 0);
	end = strrchr(line, ')');
	assert(end != NULL);
	while (*++end == ' ')
		;
	state = *end;
	assert(state != '\0');
	return state;
}

static void wait_for_stopped(pid_t pid)
{
	while (before_deadline()) {
		if (process_state(pid) == 'T')
			return;
		poll_pause();
	}
	assert(0 && "child did not stop before deadline");
}

static void wait_for_exit(pid_t pid, int *status)
{
	pid_t result;

	while (before_deadline()) {
		result = waitpid(pid, status, WNOHANG);
		assert(result == 0 || result == pid);
		if (result == pid)
			return;
		poll_pause();
	}
	assert(0 && "child did not exit before deadline");
}

static void write_executable(const char *path, const char *contents, size_t length)
{
	int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0755);

	assert(descriptor >= 0);
	assert(fchmod(descriptor, 0755) == 0);
	assert(write(descriptor, contents, length) == (ssize_t)length);
	assert(close(descriptor) == 0);
}

static void test_enoexec(void)
{
	char directory[96];
	char script[128];
	char text[128];
	char *arguments[] = { script, NULL };
	const char script_contents[] = "#!/bin/sh\necho hi\n";
	const char text_contents[] = "hi\n";
	int result;

	assert(snprintf(directory, sizeof(directory), "/tmp/jobctl-enoexec-%d", getpid()) < (int)sizeof(directory));
	assert(snprintf(script, sizeof(script), "%s/script", directory) < (int)sizeof(script));
	assert(snprintf(text, sizeof(text), "%s/text", directory) < (int)sizeof(text));
	assert(mkdir(directory, 0700) == 0);
	write_executable(script, script_contents, sizeof(script_contents) - 1);
	write_executable(text, text_contents, sizeof(text_contents) - 1);

	errno = 0;
	result = execve(script, arguments, environ);
	assert(result == -1 && errno == ENOEXEC);
	errno = 0;
	result = execve(text, arguments, environ);
	assert(result == -1 && errno == ENOEXEC);

	assert(unlink(script) == 0);
	assert(unlink(text) == 0);
	assert(rmdir(directory) == 0);
}

int main(void)
{
	pid_t child;
	int status;

	assert(clock_gettime(CLOCK_MONOTONIC, &deadline) == 0);
	deadline.tv_nsec += 900000000L;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_sec++;
		deadline.tv_nsec -= 1000000000L;
	}

	child = fork();
	assert(child >= 0);
	if (child == 0) {
		raise(SIGSTOP);
		_exit(42);
	}
	wait_for_stopped(child);
	assert(waitpid(child, &status, WNOHANG) == 0);
	assert(waitpid(child, &status, WUNTRACED) == child);
	assert(WIFSTOPPED(status));
	assert(!WIFSIGNALED(status));
	assert(!WIFEXITED(status));
	assert(WSTOPSIG(status) == SIGSTOP);
	assert(waitpid(child, &status, WUNTRACED | WNOHANG) == 0);
	assert(kill(child, SIGCONT) == 0);
	wait_for_exit(child, &status);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 42);

	child = fork();
	assert(child >= 0);
	if (child == 0) {
		assert(setpgid(0, 0) == 0);
		raise(SIGSTOP);
		_exit(42);
	}
	wait_for_stopped(child);
	assert(kill(-child, SIGCONT) == 0);
	wait_for_exit(child, &status);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 42);

	test_enoexec();
	puts("jobctl: ok");
	return 0;
}
