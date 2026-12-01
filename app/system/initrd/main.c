#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define CMDLINE_BUF_SIZE 512
#define OPT_VAL_SIZE 128

static void open_console_stdio(void)
{
    int fd = open("/dev/console", O_RDWR);

    if (fd < 0)
        exit(EXIT_FAILURE);
    if (fd != STDIN_FILENO && dup2(fd, STDIN_FILENO) < 0)
        exit(EXIT_FAILURE);
    if (fd != STDOUT_FILENO && dup2(fd, STDOUT_FILENO) < 0)
        exit(EXIT_FAILURE);
    if (fd != STDERR_FILENO && dup2(fd, STDERR_FILENO) < 0)
        exit(EXIT_FAILURE);
    if (fd > STDERR_FILENO)
        close(fd);
}

static void parse_cmdline(const char *cmdline,
                          char *root_dev, size_t root_size,
                          char *root_fstype, size_t fstype_size,
                          char *init_path, size_t init_size)
{
    const char *p = cmdline;

    while (*p) {
        const char *tok;
        size_t len = 0;

        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
            p++;
        if (!*p)
            break;
        tok = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            p++;
            len++;
        }

        if (len > 5 && !strncmp(tok, "root=", 5)) {
            size_t copy = len - 5;
            if (copy >= root_size)
                copy = root_size - 1;
            memcpy(root_dev, tok + 5, copy);
            root_dev[copy] = '\0';
        } else if (len > 11 && !strncmp(tok, "rootfstype=", 11)) {
            size_t copy = len - 11;
            if (copy >= fstype_size)
                copy = fstype_size - 1;
            memcpy(root_fstype, tok + 11, copy);
            root_fstype[copy] = '\0';
        } else if (len > 5 && !strncmp(tok, "init=", 5)) {
            size_t copy = len - 5;
            if (copy >= init_size)
                copy = init_size - 1;
            memcpy(init_path, tok + 5, copy);
            init_path[copy] = '\0';
        }
    }
}

static void read_boot_options(char *root_dev, size_t root_size,
                              char *root_fstype, size_t fstype_size,
                              char *init_path, size_t init_size)
{
    char buf[CMDLINE_BUF_SIZE];
    int fd;
    ssize_t n;

    mkdir("/proc", 0555);
    if (mount("proc", "/proc", "proc", 0, NULL) != 0)
        return;

    fd = open("/proc/cmdline", O_RDONLY);
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            parse_cmdline(buf, root_dev, root_size,
                          root_fstype, fstype_size,
                          init_path, init_size);
        }
        close(fd);
    }
    umount("/proc");
}

static int is_ramdisk_root(const char *root_dev)
{
    return !root_dev[0] ||
           !strcmp(root_dev, "/dev/rd0") ||
           !strcmp(root_dev, "rd0") ||
           !strcmp(root_dev, "ramdisk") ||
           !strcmp(root_dev, "none");
}

int main(int argc, char *argv[])
{
    char root_dev[OPT_VAL_SIZE] = "/dev/hdc5";
    char root_fstype[OPT_VAL_SIZE] = "ext2";
    char init_path[OPT_VAL_SIZE] = "/sbin/init.exe";

    (void)argc;
    open_console_stdio();

    if (getpid() != 1) {
        fprintf(stderr, "initrd must be PID 1\n");
        return EXIT_FAILURE;
    }

    read_boot_options(root_dev, sizeof(root_dev),
                      root_fstype, sizeof(root_fstype),
                      init_path, sizeof(init_path));

    if (is_ramdisk_root(root_dev)) {
        printf("[initrd] keeping initial ramdisk root (/dev/rd0)\n");
        fflush(stdout);
        argv[0] = "init";
        execv(init_path, argv);
        perror("[initrd] exec init on ramdisk failed");
        return EXIT_FAILURE;
    }

    if (mkdir("/newroot", 0755) < 0 && errno != EEXIST) {
        perror("[initrd] mkdir /newroot");
        return EXIT_FAILURE;
    }

    printf("[initrd] mounting %s (%s) at /newroot\n", root_dev, root_fstype);
    fflush(stdout);
    if (mount(root_dev, "/newroot", root_fstype, 0, NULL) < 0) {
        perror("[initrd] mount root failed");
        return EXIT_FAILURE;
    }

    if (mkdir("/newroot/oldroot", 0755) < 0 && errno != EEXIST) {
        perror("[initrd] mkdir /newroot/oldroot");
        return EXIT_FAILURE;
    }

    char *switch_argv[] = {
        "switch_root",
        "-c",
        "/dev/console",
        "/newroot",
        init_path,
        NULL,
    };
    execv("/sbin/switch_root.exe", switch_argv);
    execv("/sbin/switch_root", switch_argv);
    perror("[initrd] exec switch_root failed");
    return EXIT_FAILURE;
}
