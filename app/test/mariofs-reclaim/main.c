#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static void write_file(const char *path, size_t bytes)
{
	static const char payload[2048];
	int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	assert(descriptor >= 0);
	assert(write(descriptor, payload, bytes) == (ssize_t)bytes);
	assert(close(descriptor) == 0);
}

static fsblkcnt_t free_blocks(const char *dir)
{
	struct statvfs status;

	assert(statvfs(dir, &status) == 0);
	assert(status.f_bsize == 512);
	return status.f_bfree;
}

int main(int argc, char *argv[])
{
	const char *dir = (argc > 1 && argv[1][0]) ? argv[1] : "/tmp/mariofs-reclaim";
	char source[PATH_MAX];
	char target[PATH_MAX];
	fsblkcnt_t baseline;

	assert(snprintf(source, sizeof(source), "%s/source", dir) < (int)sizeof(source));
	assert(snprintf(target, sizeof(target), "%s/target", dir) < (int)sizeof(target));

	assert(mkdir(dir, 0700) == 0);
	write_file(source, 0);
	write_file(target, 0);
	baseline = free_blocks(dir);
	for (unsigned int round = 0; round < 256; round++) {
		write_file(source, 1530);
		assert(free_blocks(dir) + 4 == baseline);
		assert(truncate(source, 508) == 0);
		assert(free_blocks(dir) + 1 == baseline);
		assert(truncate(source, 0) == 0);
		assert(free_blocks(dir) == baseline);
	}
	write_file(target, 1530);
	assert(free_blocks(dir) + 4 == baseline);
	for (unsigned int round = 0; round < 2048; round++) {
		write_file(source, 1530);
		assert(free_blocks(dir) + 8 == baseline);
		assert(rename(source, target) == 0);
		assert(free_blocks(dir) + 4 == baseline);
	}
	assert(unlink(target) == 0);
	assert(free_blocks(dir) == baseline);
	assert(rmdir(dir) == 0);
	puts("mariofs: truncate and replacement return every freed block");
	return 0;
}
