#include <unistd.h>
#include <fcntl.h>
#include <stdio.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <signal.h>
#include <string.h>

#include <app/util.h>

int main(int argc, char *argv[], char *envp[])
{
	if (argc < 2)
		Exit();

	setsid();

	int fd = open(argv[1], O_RDWR);
	if (-1 == fd)
		Exit();

	dup2(fd, 0);
	dup2(fd, 1);
	dup2(fd, 2);

	/*
	 * init ignores SIGPIPE, but login shells and their pipeline children
	 * should inherit the default action so a producer like `yes` dies when
	 * a consumer such as `head` closes the pipe.
	 */
	HandleErr(signal(SIGPIPE, SIG_DFL));

	struct passwd *pw = getpwuid(0);
	if (pw == NULL)
		pw = getpwnam("root");
	const char *shell = pw && pw->pw_shell && pw->pw_shell[0] == '/' &&
		access(pw->pw_shell, X_OK) == 0 ? pw->pw_shell : "/bin/oksh";
	const char *user = pw && pw->pw_name && pw->pw_name[0] ? pw->pw_name : "root";
	const char *home = pw && pw->pw_dir && pw->pw_dir[0] ? pw->pw_dir : "/root";
	setenv("USER", user, 1);
	setenv("LOGNAME", user, 1);
	setenv("HOME", home, 1);
	setenv("SHELL", shell, 1);
	setenv("TERM", "xterm", 0);
	setenv("TERMINFO", "/usr/share/terminfo", 0);
	chdir("/");

	RunL((char *)shell, "-l", NULL);

	while (1)
		pause();
}
