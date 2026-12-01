#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static int call_pivot_root(const char *new_root, const char *put_old)
{
	errno = 0;
	if (syscall(SYS_pivot_root, new_root, put_old) == 0)
		return 0;
	return -errno;
}

int main(int argc, char *argv[])
{
	const char *base = (argc > 1 && argv[1][0]) ? argv[1] : "/tmp/pivot-root-test";
	char dir_plain[256];
	char dir_mnt[256];
	char dir_put[256];
	char file_regular[256];
	int fd;
	pid_t pid;
	int status;

	assert(snprintf(dir_plain, sizeof(dir_plain), "%s/plain", base) < (int)sizeof(dir_plain));
	assert(snprintf(dir_mnt, sizeof(dir_mnt), "%s/mnt", base) < (int)sizeof(dir_mnt));
	assert(snprintf(dir_put, sizeof(dir_put), "%s/mnt/quick", base) < (int)sizeof(dir_put));
	assert(snprintf(file_regular, sizeof(file_regular), "%s/file", base) < (int)sizeof(file_regular));

	mkdir(base, 0755);
	mkdir(dir_plain, 0755);
	mkdir(dir_mnt, 0755);
	fd = open(file_regular, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	assert(fd >= 0);
	close(fd);

	/* Missing paths -> ENOENT */
	assert(call_pivot_root("/tmp/no-such-pivot-root", dir_plain) == -ENOENT);
	assert(call_pivot_root(dir_plain, "/tmp/no-such-put-old") == -ENOENT);

	/* Non-directory -> ENOTDIR */
	assert(call_pivot_root(file_regular, dir_plain) == -ENOTDIR);
	assert(call_pivot_root(dir_plain, file_regular) == -ENOTDIR);

	/* new_root is not a mountpoint (same sb as /) -> EINVAL */
	assert(call_pivot_root(dir_plain, dir_mnt) == -EINVAL);

	/* Mount /dev/rd2 (which has quick/brown/fox.txt) at dir_mnt */
	assert(mount("/dev/rd2", dir_mnt, "mariofs", 0, NULL) == 0);

	/* put_old equal to new_root -> EINVAL */
	assert(call_pivot_root(dir_mnt, dir_mnt) == -EINVAL);

	/* put_old outside new_root's filesystem -> EINVAL */
	assert(call_pivot_root(dir_mnt, dir_plain) == -EINVAL);

	/* Calling from a chroot (current->fs->root != global /) -> EINVAL */
	pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		if (chroot(dir_plain) != 0)
			_exit(2);
		if (call_pivot_root("/", "/") != -EINVAL)
			_exit(3);
		_exit(0);
	}
	assert(waitpid(pid, &status, 0) == pid);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* Busy put_old (open directory fd raising i_count > 1) -> EBUSY */
	fd = open(dir_put, O_RDONLY | O_DIRECTORY);
	assert(fd >= 0);
	assert(call_pivot_root(dir_mnt, dir_put) == -EBUSY);
	close(fd);

	/* Unmounting active / block device must fail with EBUSY */
	errno = 0;
	assert(umount("/dev/hdc5") < 0 && errno == EBUSY);

	assert(umount(dir_mnt) == 0);
	unlink(file_regular);
	rmdir(dir_mnt);
	rmdir(dir_plain);
	rmdir(base);

	puts("pivot_root: validation checks passed");
	return 0;
}
