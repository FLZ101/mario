#include "telemetry.h"

#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mario/process.h>
#include <pthread.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

void *wait_thread(void *)
{
	for (;;)
		pause();
}

[[noreturn]] void signal_target(bool ignore_term)
{
	if (ignore_term)
		assert(signal(SIGTERM, SIG_IGN) != SIG_ERR);
	pthread_t worker;
	assert(pthread_create(&worker, nullptr, wait_thread, nullptr) == 0);
	char name[16] = {};
	std::strcpy(name, ignore_term ? "monitor-force" : "monitor-end");
	assert(prctl(PR_SET_NAME, name, 0UL, 0UL, 0UL) == 0);
	for (;;)
		pause();
}

int checked_signal(monitor::Identity identity, int sig)
{
	return prctl(MARIO_PR_SIGNAL_PROCESS, static_cast<unsigned long>(identity.pid),
		static_cast<unsigned long>(identity.start_ticks), static_cast<unsigned long>(sig), 0UL);
}

void check_signal(bool force)
{
	const auto pid = fork();
	assert(pid >= 0);
	if (!pid)
		signal_target(force);
	monitor::ProcSource source;
	std::optional<monitor::Identity> leader, worker;
	for (int attempt = 0; attempt < 100 && (!leader || !worker); ++attempt) {
		for (const auto &task : monitor::sample(source).tasks) {
			if (task.tgid != pid)
				continue;
			if (task.identity.pid != pid)
				worker = task.identity;
			else if (task.name == (force ? "monitor-force" : "monitor-end"))
				leader = task.identity;
		}
		if (!leader || !worker)
			usleep(20000);
	}
	assert(leader && worker);
	assert(checked_signal({pid, leader->start_ticks + 1}, SIGKILL) < 0 && errno == ESRCH);
	assert(checked_signal(*worker, SIGKILL) < 0 && errno == ESRCH);
	assert(waitpid(pid, nullptr, WNOHANG) == 0);
	assert(checked_signal(*leader, SIGTERM) == 0);
	if (force) {
		assert(kill(pid, SIGSTOP) == 0);
		assert(waitpid(pid, nullptr, WUNTRACED) == pid);
		assert(checked_signal(*leader, SIGKILL) == 0);
	}
	int status;
	assert(waitpid(pid, &status, 0) == pid);
	assert(WIFSIGNALED(status) && WTERMSIG(status) == (force ? SIGKILL : SIGTERM));
	assert(checked_signal(*leader, SIGKILL) < 0 && errno == ESRCH);
	for (const auto &task : monitor::sample(source).tasks)
		assert(task.tgid != pid || task.state == 'Z');
}

void *exit_thread(void *)
{
	std::_Exit(37);
}

int signal_checks()
{
	assert(checked_signal({1, 0}, SIGKILL) < 0 && errno == EPERM);
	assert(checked_signal({getpid(), 0}, SIGKILL) < 0 && errno == EPERM);
	assert(checked_signal({0, 0}, SIGKILL) < 0 && errno == EINVAL);
	check_signal(false);
	check_signal(true);
	const auto pid = fork();
	assert(pid >= 0);
	if (!pid) {
		pthread_t worker;
		assert(pthread_create(&worker, nullptr, exit_thread, nullptr) == 0);
		for (;;)
			pause();
	}
	int status;
	assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 37);
	std::puts("monitor signals: process identity, protection and thread-group exit verified");
	return 0;
}

}

int main(int argc, char **argv)
{
	if (argc == 2 && !std::strcmp(argv[1], "signal-checks"))
		return signal_checks();
	return 2;
}
