#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static void usage(const char *prog)
{
    fprintf(stderr, "usage: %s [-c console] newroot init [args...]\n", prog);
    exit(EXIT_FAILURE);
}

static int reopen_console(const char *console)
{
    int fd = open(console, O_RDWR);

    if (fd < 0)
        return -1;
    if (fd != STDIN_FILENO && dup2(fd, STDIN_FILENO) < 0) {
        close(fd);
        return -1;
    }
    if (fd != STDOUT_FILENO && dup2(fd, STDOUT_FILENO) < 0) {
        close(fd);
        return -1;
    }
    if (fd != STDERR_FILENO && dup2(fd, STDERR_FILENO) < 0) {
        close(fd);
        return -1;
    }
    if (fd > STDERR_FILENO)
        close(fd);
    return 0;
}

int main(int argc, char *argv[])
{
    const char *console = "/dev/console";
    const char *newroot;
    char **init_argv;
    struct stat root_st;
    struct stat new_st;
    int opt;

    while ((opt = getopt(argc, argv, "+c:")) != -1) {
        switch (opt) {
        case 'c':
            console = optarg;
            break;
        default:
            usage(argv[0]);
        }
    }

    if (argc - optind < 2)
        usage(argv[0]);

    if (getpid() != 1) {
        fprintf(stderr, "switch_root: must run as PID 1\n");
        return EXIT_FAILURE;
    }

    newroot = argv[optind];
    init_argv = &argv[optind + 1];

    if (stat("/", &root_st) < 0) {
        perror("switch_root: stat /");
        return EXIT_FAILURE;
    }
    if (stat(newroot, &new_st) < 0) {
        perror("switch_root: stat newroot");
        return EXIT_FAILURE;
    }
    if (!S_ISDIR(new_st.st_mode)) {
        fprintf(stderr, "switch_root: %s is not a directory\n", newroot);
        return EXIT_FAILURE;
    }
    if (new_st.st_dev == root_st.st_dev) {
        fprintf(stderr, "switch_root: %s is on the same filesystem as /\n", newroot);
        return EXIT_FAILURE;
    }

    if (chdir(newroot) < 0) {
        perror("switch_root: chdir newroot");
        return EXIT_FAILURE;
    }
    if (mkdir("oldroot", 0755) < 0 && errno != EEXIST) {
        perror("switch_root: mkdir oldroot");
        return EXIT_FAILURE;
    }
    if (syscall(SYS_pivot_root, ".", "oldroot") < 0) {
        perror("switch_root: pivot_root");
        return EXIT_FAILURE;
    }
    if (chdir("/") < 0) {
        perror("switch_root: chdir /");
        return EXIT_FAILURE;
    }

    if (console && console[0] && reopen_console(console) < 0) {
        perror("switch_root: reopen console");
        return EXIT_FAILURE;
    }

    execv(init_argv[0], init_argv);
    perror("switch_root: execv init");
    return EXIT_FAILURE;
}
