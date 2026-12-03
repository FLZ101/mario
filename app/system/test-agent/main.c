#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_SERIAL_DEVICE "/dev/ttyS1"
#define DEFAULT_SHELL_PATH "/bin/oksh"
#define EXEC_OUTPUT_CAP (512U * 1024U)
#define READ_FILE_MAX_CAP (4U * 1024U * 1024U)
#define MAX_LINE_CAP (8U * 1024U * 1024U)
#define MAX_TRACKED_PIDS 1024
#define MAX_TRACKED_MOUNTS 128

static const char *g_proc_root = "/proc";
static const char *g_tmp_root = "/tmp";
static const char *g_shell_path = DEFAULT_SHELL_PATH;

struct byte_buf {
    unsigned char *data;
    size_t len;
    size_t cap;
};

static void buf_free(struct byte_buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int buf_reserve(struct byte_buf *b, size_t need)
{
    size_t new_cap;
    unsigned char *next;

    if (need <= b->cap)
        return 0;
    new_cap = b->cap ? b->cap : 256;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = need;
            break;
        }
        new_cap *= 2;
    }
    next = realloc(b->data, new_cap);
    if (!next)
        return -1;
    b->data = next;
    b->cap = new_cap;
    return 0;
}

static int buf_append(struct byte_buf *b, const void *src, size_t n)
{
    if (n == 0)
        return 0;
    if (b->len > SIZE_MAX - n)
        return -1;
    if (buf_reserve(b, b->len + n) < 0)
        return -1;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(unsigned int ms)
{
    struct timespec req;

    req.tv_sec = (time_t)(ms / 1000U);
    req.tv_nsec = (long)(ms % 1000U) * 1000000L;
    while (nanosleep(&req, &req) < 0 && errno == EINTR)
        ;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;

    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                sleep_ms(1);
                continue;
            }
            return -1;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_fmt(int fd, const char *fmt, ...)
{
    char stack_buf[512];
    va_list ap;
    int needed;

    va_start(ap, fmt);
    needed = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (needed < 0)
        return -1;
    if ((size_t)needed < sizeof(stack_buf))
        return write_all(fd, stack_buf, (size_t)needed);

    char *heap_buf = malloc((size_t)needed + 1);
    if (!heap_buf)
        return -1;
    va_start(ap, fmt);
    vsnprintf(heap_buf, (size_t)needed + 1, fmt, ap);
    va_end(ap);
    int rc = write_all(fd, heap_buf, (size_t)needed);
    free(heap_buf);
    return rc;
}

static int send_hex_reply(int fd, const char *prefix, const unsigned char *data, size_t len)
{
    static const char hex_digits[] = "0123456789abcdef";
    size_t prefix_len = strlen(prefix);
    size_t total;
    char *out;

    if (len > (SIZE_MAX - prefix_len - 2) / 2)
        return -1;
    total = prefix_len + len * 2 + 1;
    out = malloc(total);
    if (!out)
        return -1;
    memcpy(out, prefix, prefix_len);
    for (size_t i = 0; i < len; i++) {
        out[prefix_len + i * 2] = hex_digits[(data[i] >> 4) & 0x0f];
        out[prefix_len + i * 2 + 1] = hex_digits[data[i] & 0x0f];
    }
    out[total - 1] = '\n';
    int rc = write_all(fd, out, total);
    free(out);
    return rc;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

static int hex_decode(const char *hex, unsigned char **out_buf, size_t *out_len)
{
    size_t slen;
    size_t blen;
    unsigned char *buf;

    if (!hex)
        return -1;
    if (strcmp(hex, "-") == 0) {
        buf = malloc(1);
        if (!buf)
            return -1;
        buf[0] = '\0';
        *out_buf = buf;
        *out_len = 0;
        return 0;
    }

    slen = strlen(hex);
    if ((slen & 1U) != 0)
        return -1;
    blen = slen / 2;
    buf = malloc(blen + 1);
    if (!buf)
        return -1;
    for (size_t i = 0; i < blen; i++) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            free(buf);
            return -1;
        }
        buf[i] = (unsigned char)((hi << 4) | lo);
    }
    buf[blen] = '\0';
    *out_buf = buf;
    *out_len = blen;
    return 0;
}

static int decode_cstr_path(const char *hex, char **out_path)
{
    unsigned char *raw = NULL;
    size_t len = 0;

    if (hex_decode(hex, &raw, &len) < 0)
        return -1;
    if (len == 0 || memchr(raw, '\0', len) != NULL) {
        free(raw);
        return -1;
    }
    *out_path = (char *)raw;
    return 0;
}

static char *next_token(char **cursor)
{
    char *p = *cursor;
    char *start;

    if (!p)
        return NULL;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0') {
        *cursor = p;
        return NULL;
    }
    start = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p) {
        *p = '\0';
        p++;
    }
    *cursor = p;
    return start;
}

static int parse_u64(const char *tok, int base, uint64_t *out)
{
    char *end = NULL;
    unsigned long long val;

    if (!tok || !tok[0] || tok[0] == '-' || tok[0] == '+')
        return -1;
    errno = 0;
    val = strtoull(tok, &end, base);
    if (errno != 0 || !end || *end != '\0')
        return -1;
    *out = (uint64_t)val;
    return 0;
}

static void drain_pipe_nonblock(int pipe_fd, struct byte_buf *out)
{
    unsigned char chunk[4096];

    for (;;) {
        ssize_t n = read(pipe_fd, chunk, sizeof(chunk));
        if (n > 0) {
            if (out->len < EXEC_OUTPUT_CAP) {
                size_t room = EXEC_OUTPUT_CAP - out->len;
                size_t take = (size_t)n < room ? (size_t)n : room;
                (void)buf_append(out, chunk, take);
            }
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
}

static void handle_exec(int serial_fd, const char *id, char *rest)
{
    char *timeout_tok = next_token(&rest);
    char *script_hex = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t timeout_ms = 0;
    unsigned char *script = NULL;
    size_t script_len = 0;
    int pipefd[2] = {-1, -1};
    pid_t child_pid;

    if (!timeout_tok || !script_hex || extra ||
        parse_u64(timeout_tok, 10, &timeout_ms) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (hex_decode(script_hex, &script, &script_len) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (memchr(script, '\0', script_len) != NULL) {
        free(script);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (pipe(pipefd) < 0) {
        int err = errno;
        free(script);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, err);
        return;
    }
    (void)set_cloexec(pipefd[0]);
    (void)set_cloexec(pipefd[1]);

    child_pid = fork();
    if (child_pid < 0) {
        int err = errno;
        close(pipefd[0]);
        close(pipefd[1]);
        free(script);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, err);
        return;
    }

    if (child_pid == 0) {
        int null_fd;

        close(pipefd[0]);
        (void)setsid();
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);

        null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0) {
            if (null_fd != STDIN_FILENO) {
                dup2(null_fd, STDIN_FILENO);
                close(null_fd);
            }
        }
        if (pipefd[1] != STDOUT_FILENO)
            dup2(pipefd[1], STDOUT_FILENO);
        if (pipefd[1] != STDERR_FILENO)
            dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO)
            close(pipefd[1]);

        setenv("PATH", "/bin:/usr/bin:/bin/toybox:/usr/bin/sbase:/usr/bin/ubase", 1);
        setenv("HOME", "/root", 1);
        setenv("TERM", "xterm-256color", 1);
        if (chdir("/") < 0) { /* ignore */ }

        execl(g_shell_path, "oksh", "-c", (char *)script, NULL);
        _exit(127);
    }

    close(pipefd[1]);
    free(script);

    struct byte_buf output = {0};
    uint64_t start_ms = monotonic_ms();
    int status = 0;
    int timed_out = 0;

    for (;;) {
        pid_t w = waitpid(child_pid, &status, WNOHANG);
        if (w == child_pid) {
            (void)set_nonblock(pipefd[0]);
            drain_pipe_nonblock(pipefd[0], &output);
            break;
        }

        uint64_t elapsed = monotonic_ms() - start_ms;
        if (elapsed >= timeout_ms) {
            timed_out = 1;
            (void)kill(-child_pid, SIGKILL);
            (void)kill(child_pid, SIGKILL);
            while (waitpid(child_pid, &status, 0) < 0 && errno == EINTR)
                ;
            (void)set_nonblock(pipefd[0]);
            drain_pipe_nonblock(pipefd[0], &output);
            break;
        }

        uint64_t rem = timeout_ms - elapsed;
        int poll_ms = rem < 10ULL ? (int)rem : 10;
        struct pollfd pfd;
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        pfd.revents = 0;

        int prc = poll(&pfd, 1, poll_ms);
        if (prc > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
            unsigned char chunk[4096];
            ssize_t n = read(pipefd[0], chunk, sizeof(chunk));
            if (n > 0 && output.len < EXEC_OUTPUT_CAP) {
                size_t room = EXEC_OUTPUT_CAP - output.len;
                size_t take = (size_t)n < room ? (size_t)n : room;
                (void)buf_append(&output, chunk, take);
            }
        }
    }

    close(pipefd[0]);

    char prefix[128];
    if (timed_out) {
        snprintf(prefix, sizeof(prefix), "RES %s TIMEOUT ", id);
        send_hex_reply(serial_fd, prefix, output.data, output.len);
    } else {
        int exit_code = 0;
        if (WIFEXITED(status))
            exit_code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status))
            exit_code = 128 + WTERMSIG(status);
        snprintf(prefix, sizeof(prefix), "RES %s EXIT %d ", id, exit_code);
        send_hex_reply(serial_fd, prefix, output.data, output.len);
    }

    buf_free(&output);
}

static int check_file_mode(const char *path, int mode)
{
    struct stat st;
    int rc = stat(path, &st);

    if (mode == 0) /* exists */
        return rc == 0;
    if (mode == 1) /* absent */
        return rc < 0 && errno == ENOENT;
    if (mode == 2) /* nonempty */
        return rc == 0 && st.st_size > 0;
    return 0;
}

static void handle_wait_file(int serial_fd, const char *id, char *rest)
{
    char *timeout_tok = next_token(&rest);
    char *mode_tok = next_token(&rest);
    char *path_hex = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t timeout_ms = 0;
    int mode = -1;
    char *path = NULL;

    if (!timeout_tok || !mode_tok || !path_hex || extra ||
        parse_u64(timeout_tok, 10, &timeout_ms) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (strcmp(mode_tok, "exists") == 0)
        mode = 0;
    else if (strcmp(mode_tok, "absent") == 0)
        mode = 1;
    else if (strcmp(mode_tok, "nonempty") == 0)
        mode = 2;
    else {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (decode_cstr_path(path_hex, &path) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    uint64_t start_ms = monotonic_ms();
    for (;;) {
        if (check_file_mode(path, mode)) {
            free(path);
            send_fmt(serial_fd, "RES %s OK\n", id);
            return;
        }
        uint64_t elapsed = monotonic_ms() - start_ms;
        if (elapsed >= timeout_ms) {
            free(path);
            send_fmt(serial_fd, "RES %s TIMEOUT\n", id);
            return;
        }
        uint64_t rem = timeout_ms - elapsed;
        sleep_ms(rem < 10ULL ? (unsigned int)rem : 10U);
    }
}

static int read_entire_file_capped(const char *path, size_t max_bytes, struct byte_buf *out)
{
    int fd = open(path, O_RDONLY | O_NOCTTY);
    if (fd < 0)
        return -1;

    unsigned char chunk[4096];
    while (out->len < max_bytes) {
        size_t want = max_bytes - out->len;
        if (want > sizeof(chunk))
            want = sizeof(chunk);
        ssize_t n = read(fd, chunk, want);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int err = errno;
            close(fd);
            errno = err;
            return -1;
        }
        if (n == 0)
            break;
        if (buf_append(out, chunk, (size_t)n) < 0) {
            close(fd);
            errno = ENOMEM;
            return -1;
        }
    }
    close(fd);
    return 0;
}

static int match_substr(const unsigned char *hay, size_t hay_len,
                        const unsigned char *needle, size_t needle_len)
{
    if (needle_len == 0)
        return 1;
    if (hay_len < needle_len)
        return 0;
    for (size_t i = 0; i + needle_len <= hay_len; i++) {
        if (memcmp(hay + i, needle, needle_len) == 0)
            return 1;
    }
    return 0;
}

static int match_line(const unsigned char *hay, size_t hay_len,
                      const unsigned char *needle, size_t needle_len)
{
    size_t pos = 0;

    while (pos <= hay_len) {
        size_t nl = pos;
        while (nl < hay_len && hay[nl] != '\n')
            nl++;
        size_t line_len = nl - pos;
        if (line_len > 0 && hay[pos + line_len - 1] == '\r')
            line_len--;
        if (line_len == needle_len &&
            (needle_len == 0 || memcmp(hay + pos, needle, needle_len) == 0)) {
            return 1;
        }
        if (nl >= hay_len)
            break;
        pos = nl + 1;
    }
    return 0;
}

static void handle_wait_file_text(int serial_fd, const char *id, char *rest)
{
    char *timeout_tok = next_token(&rest);
    char *mode_tok = next_token(&rest);
    char *path_hex = next_token(&rest);
    char *needle_hex = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t timeout_ms = 0;
    int line_mode = 0;
    char *path = NULL;
    unsigned char *needle = NULL;
    size_t needle_len = 0;

    if (!timeout_tok || !mode_tok || !path_hex || !needle_hex || extra ||
        parse_u64(timeout_tok, 10, &timeout_ms) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (strcmp(mode_tok, "substr") == 0)
        line_mode = 0;
    else if (strcmp(mode_tok, "line") == 0)
        line_mode = 1;
    else {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (decode_cstr_path(path_hex, &path) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (hex_decode(needle_hex, &needle, &needle_len) < 0) {
        free(path);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (line_mode && needle_len > 0 && needle[needle_len - 1] == '\n') {
        needle_len--;
        if (needle_len > 0 && needle[needle_len - 1] == '\r')
            needle_len--;
    }

    uint64_t start_ms = monotonic_ms();
    for (;;) {
        struct byte_buf content = {0};
        if (read_entire_file_capped(path, READ_FILE_MAX_CAP, &content) == 0) {
            int matched = line_mode
                ? match_line(content.data, content.len, needle, needle_len)
                : match_substr(content.data, content.len, needle, needle_len);
            buf_free(&content);
            if (matched) {
                free(path);
                free(needle);
                send_fmt(serial_fd, "RES %s OK\n", id);
                return;
            }
        } else {
            buf_free(&content);
        }

        uint64_t elapsed = monotonic_ms() - start_ms;
        if (elapsed >= timeout_ms) {
            free(path);
            free(needle);
            send_fmt(serial_fd, "RES %s TIMEOUT\n", id);
            return;
        }
        uint64_t rem = timeout_ms - elapsed;
        sleep_ms(rem < 15ULL ? (unsigned int)rem : 15U);
    }
}

static void handle_read_file(int serial_fd, const char *id, char *rest)
{
    char *max_tok = next_token(&rest);
    char *path_hex = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t max_bytes = 0;
    char *path = NULL;

    if (!max_tok || !path_hex || extra || parse_u64(max_tok, 10, &max_bytes) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (max_bytes > READ_FILE_MAX_CAP)
        max_bytes = READ_FILE_MAX_CAP;

    if (decode_cstr_path(path_hex, &path) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    struct byte_buf content = {0};
    if (read_entire_file_capped(path, (size_t)max_bytes, &content) < 0) {
        int err = errno;
        free(path);
        buf_free(&content);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, err);
        return;
    }
    free(path);

    char prefix[128];
    snprintf(prefix, sizeof(prefix), "RES %s OK ", id);
    send_hex_reply(serial_fd, prefix, content.data, content.len);
    buf_free(&content);
}

static int write_file_direct(const char *path, const unsigned char *data,
                             size_t data_len, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOCTTY, mode);
    if (fd < 0)
        return -1;
    if (write_all(fd, data, data_len) < 0) {
        int err = errno;
        close(fd);
        errno = err;
        return -1;
    }
    close(fd);
    if (chmod(path, mode) < 0)
        return -1;
    return 0;
}

static int write_file_atomic_or_trunc(const char *path, const unsigned char *data,
                                      size_t data_len, mode_t mode)
{
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISREG(st.st_mode))
        return write_file_direct(path, data, data_len, mode);

    char tmp_path[PATH_MAX];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.ta-%d", path, (int)getpid());
    if (n > 0 && (size_t)n < sizeof(tmp_path)) {
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOCTTY, mode);
        if (fd >= 0) {
            if (write_all(fd, data, data_len) == 0) {
                close(fd);
                if (chmod(tmp_path, mode) == 0 && rename(tmp_path, path) == 0)
                    return 0;
            } else {
                close(fd);
            }
            (void)unlink(tmp_path);
        }
    }
    return write_file_direct(path, data, data_len, mode);
}

static void handle_write_file(int serial_fd, const char *id, char *rest)
{
    char *mode_tok = next_token(&rest);
    char *path_hex = next_token(&rest);
    char *data_hex = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t mode_val = 0;
    char *path = NULL;
    unsigned char *data = NULL;
    size_t data_len = 0;

    if (!mode_tok || !path_hex || !data_hex || extra ||
        parse_u64(mode_tok, 8, &mode_val) < 0 || mode_val > 07777ULL) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (decode_cstr_path(path_hex, &path) < 0) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (hex_decode(data_hex, &data, &data_len) < 0) {
        free(path);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (write_file_atomic_or_trunc(path, data, data_len, (mode_t)mode_val) < 0) {
        int err = errno;
        free(path);
        free(data);
        send_fmt(serial_fd, "RES %s ERR %d\n", id, err);
        return;
    }

    free(path);
    free(data);
    send_fmt(serial_fd, "RES %s OK\n", id);
}

static int read_small_proc_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t total = 0;
    while (total + 1 < cap) {
        ssize_t n = read(fd, buf + total, cap - 1 - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return (int)total;
}

static const char *path_basename_str(const char *s)
{
    const char *slash = strrchr(s, '/');
    return slash ? slash + 1 : s;
}

static int name_matches(const char *actual, const char *want)
{
    if (!actual || !actual[0])
        return 0;
    const char *base = path_basename_str(actual);
    if (strcmp(base, want) == 0)
        return 1;
    size_t wlen = strlen(want);
    if (strncmp(base, want, wlen) == 0 && strcmp(base + wlen, ".exe") == 0)
        return 1;
    return 0;
}

static int is_preserved_process_name(const char *name, int keep_wm)
{
    if (!name || !name[0])
        return 0;
    if (name_matches(name, "init") ||
        name_matches(name, "test-agent") ||
        name_matches(name, "getty") ||
        name_matches(name, "sshd")) {
        return 1;
    }
    if (keep_wm &&
        (name_matches(name, "mario-wm") || name_matches(name, "mario-desktop"))) {
        return 1;
    }
    return 0;
}

static int is_getty_child_pid(pid_t pid)
{
    char path[PATH_MAX];
    char stat_buf[256];
    int n;

    snprintf(path, sizeof(path), "%s/%d/stat", g_proc_root, (int)pid);
    n = read_small_proc_file(path, stat_buf, sizeof(stat_buf));
    if (n <= 0)
        return 0;
    char *rparen = strrchr(stat_buf, ')');
    if (!rparen || rparen[1] != ' ' || !rparen[2])
        return 0;
    int ppid = 0;
    if (sscanf(rparen + 3, "%d", &ppid) != 1 || ppid <= 1)
        return 0;
    char pcomm[128];
    snprintf(path, sizeof(path), "%s/%d/cmdline", g_proc_root, ppid);
    int plen = read_small_proc_file(path, pcomm, sizeof(pcomm));
    if (plen <= 0)
        return 0;
    while (plen > 0 && (pcomm[plen - 1] == '\n' || pcomm[plen - 1] == '\r'))
        pcomm[--plen] = '\0';
    return name_matches(pcomm, "getty");
}

static int should_preserve_pid(pid_t pid, pid_t self_pid, int keep_wm)
{
    char path[PATH_MAX];
    char cmdline[256];
    char comm[128];
    int cmd_len;
    int comm_len;

    if (pid <= 1 || pid == self_pid || is_getty_child_pid(pid))
        return 1;

    snprintf(path, sizeof(path), "%s/%d/cmdline", g_proc_root, (int)pid);
    cmd_len = read_small_proc_file(path, cmdline, sizeof(cmdline));
    if (cmd_len < 0)
        return 1; /* Process already vanished */
    while (cmd_len > 0 && (cmdline[cmd_len - 1] == '\n' || cmdline[cmd_len - 1] == '\r'))
        cmdline[--cmd_len] = '\0';
    if (cmd_len == 0)
        return 1; /* Empty cmdline -> kernel thread */
    if (cmdline[0] == '[' && cmdline[strlen(cmdline) - 1] == ']')
        return 1; /* Mario kernel thread comm like [net] or [fbcon] */

    /* Extract argv[0] token (NUL-separated on Linux,comm on Mario). */
    if (is_preserved_process_name(cmdline, keep_wm))
        return 1;

    snprintf(path, sizeof(path), "%s/%d/comm", g_proc_root, (int)pid);
    comm_len = read_small_proc_file(path, comm, sizeof(comm));
    if (comm_len > 0) {
        while (comm_len > 0 && (comm[comm_len - 1] == '\n' || comm[comm_len - 1] == '\r'))
            comm[--comm_len] = '\0';
        if (comm[0] == '[' && comm[comm_len - 1] == ']')
            return 1;
        if (is_preserved_process_name(comm, keep_wm))
            return 1;
    }

    return 0;
}

static int pid_exists_in_proc(pid_t pid)
{
    char path[PATH_MAX];
    char stat_buf[256];
    int n;

    snprintf(path, sizeof(path), "%s/%d/stat", g_proc_root, (int)pid);
    n = read_small_proc_file(path, stat_buf, sizeof(stat_buf));
    if (n <= 0) {
        struct stat st;
        snprintf(path, sizeof(path), "%s/%d", g_proc_root, (int)pid);
        return stat(path, &st) == 0;
    }
    char *rparen = strrchr(stat_buf, ')');
    if (rparen && rparen[1] == ' ' && rparen[2] == 'Z') {
        (void)waitpid(pid, NULL, WNOHANG);
        return 0;
    }
    return 1;
}

static void reset_kill_processes(int keep_wm)
{
    DIR *dir = opendir(g_proc_root);
    if (!dir)
        return;

    pid_t self_pid = getpid();
    pid_t killed[MAX_TRACKED_PIDS];
    size_t killed_count = 0;
    struct dirent *de;

    while ((de = readdir(dir)) != NULL) {
        const char *p = de->d_name;
        if (!isdigit((unsigned char)*p))
            continue;
        char *end = NULL;
        long val = strtol(p, &end, 10);
        if (!end || *end != '\0' || val <= 1)
            continue;
        pid_t pid = (pid_t)val;
        if (should_preserve_pid(pid, self_pid, keep_wm))
            continue;
        if (kill(pid, SIGKILL) == 0 || errno != ESRCH) {
            if (killed_count < MAX_TRACKED_PIDS)
                killed[killed_count++] = pid;
        }
    }
    closedir(dir);

    if (killed_count == 0)
        return;

    uint64_t start_ms = monotonic_ms();
    for (;;) {
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
        int alive = 0;
        for (size_t i = 0; i < killed_count; i++) {
            if (killed[i] > 0 && pid_exists_in_proc(killed[i])) {
                alive = 1;
            } else {
                killed[i] = 0;
            }
        }
        if (!alive)
            break;
        uint64_t elapsed = monotonic_ms() - start_ms;
        if (elapsed >= 1000ULL)
            break;
        sleep_ms(10U);
    }
}

static int should_umount_target(const char *mp)
{
    if (!mp)
        return 0;
    if (strcmp(mp, "/mnt/hdc5") == 0 || strncmp(mp, "/mnt/hdc5/", 10) == 0)
        return 0;
    if (strcmp(mp, "/mnt") == 0 || strncmp(mp, "/mnt/", 5) == 0)
        return 1;
    if (strncmp(mp, "/tmp/", 5) == 0)
        return 1;
    return 0;
}

static void reset_umount_extras(void)
{
    char mounts_path[PATH_MAX];
    struct byte_buf content = {0};

    snprintf(mounts_path, sizeof(mounts_path), "%s/mounts", g_proc_root);
    if (read_entire_file_capped(mounts_path, 65536U, &content) < 0) {
        buf_free(&content);
        return;
    }
    if (buf_append(&content, "", 1) < 0) {
        buf_free(&content);
        return;
    }

    char *targets[MAX_TRACKED_MOUNTS];
    size_t count = 0;
    char *save_line = NULL;
    for (char *line = strtok_r((char *)content.data, "\n", &save_line);
         line != NULL;
         line = strtok_r(NULL, "\n", &save_line)) {
        char *save_tok = NULL;
        char *src = strtok_r(line, " \t", &save_tok);
        char *mp = strtok_r(NULL, " \t", &save_tok);
        (void)src;
        if (!mp || !should_umount_target(mp))
            continue;
        if (count < MAX_TRACKED_MOUNTS) {
            targets[count] = strdup(mp);
            if (targets[count])
                count++;
        }
    }
    buf_free(&content);

    /* Unmount in reverse order so nested mounts detach cleanly first. */
    for (size_t i = count; i > 0; i--) {
        (void)umount(targets[i - 1]);
        free(targets[i - 1]);
    }
}

static void remove_tree_entry(const char *path)
{
    struct stat st;

    if (lstat(path, &st) < 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        (void)unlink(path);
        return;
    }

    DIR *dir = opendir(path);
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
                continue;
            char child[PATH_MAX];
            int n = snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            if (n > 0 && (size_t)n < sizeof(child))
                remove_tree_entry(child);
        }
        closedir(dir);
    }
    (void)rmdir(path);
}

static int is_preserved_tmp_entry(const char *name, int keep_wm)
{
    if (strcmp(name, ".mario-sshd-lock") == 0 ||
        strcmp(name, ".mario-eth0-lock") == 0 ||
        strcmp(name, "sshd.log") == 0 ||
        strcmp(name, "ssh-keygen.log") == 0 ||
        strcmp(name, "test-agent.log") == 0) {
        return 1;
    }
    if (keep_wm &&
        (strcmp(name, "mario-wm.sock") == 0 ||
         strcmp(name, "mario-wm.started") == 0 ||
         strcmp(name, "mario-wm.ready") == 0 ||
         strcmp(name, "mario-wm.frame") == 0 ||
         strcmp(name, "mario-wm.log") == 0)) {
        return 1;
    }
    return 0;
}

static void reset_clean_tmp(int keep_wm)
{
    DIR *dir = opendir(g_tmp_root);
    if (!dir)
        return;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (is_preserved_tmp_entry(de->d_name, keep_wm))
            continue;
        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", g_tmp_root, de->d_name);
        if (n > 0 && (size_t)n < sizeof(full))
            remove_tree_entry(full);
    }
    closedir(dir);
}

static void handle_reset(int serial_fd, const char *id, char *rest)
{
    char *keep_tok = next_token(&rest);
    char *extra = next_token(&rest);
    int keep_wm = 1;

    if (!keep_tok || extra) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }
    if (strcmp(keep_tok, "0") == 0)
        keep_wm = 0;
    else if (strcmp(keep_tok, "1") == 0)
        keep_wm = 1;
    else {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
        return;
    }

    if (strcmp(g_proc_root, "-") != 0) {
        reset_kill_processes(keep_wm);
        reset_umount_extras();
    }
    reset_clean_tmp(keep_wm);
    send_fmt(serial_fd, "RES %s OK\n", id);
}


static uint16_t get_u16_le(const unsigned char *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_u32_le(const unsigned char *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const unsigned char *p)
{
    return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static void put_u16_le(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
}

static void put_u32_le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
    p[2] = (unsigned char)((v >> 16) & 0xffU);
    p[3] = (unsigned char)((v >> 24) & 0xffU);
}

static int read_exact_timeout(int fd, unsigned char *buf, size_t len, uint64_t deadline_ms)
{
    size_t off = 0;
    while (off < len) {
        uint64_t now = monotonic_ms();
        if (now >= deadline_ms) {
            errno = ETIMEDOUT;
            return -1;
        }
        uint64_t rem = deadline_ms - now;
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, rem > 100ULL ? 100 : (int)rem);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            continue;
        ssize_t n = recv(fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = ECONNRESET;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int recv_wm_message(int fd, uint16_t *type_out, unsigned char *payload,
                           size_t payload_cap, size_t *payload_len_out, uint64_t deadline_ms)
{
    unsigned char hdr[8];
    if (read_exact_timeout(fd, hdr, sizeof(hdr), deadline_ms) < 0)
        return -1;
    uint32_t total_len = get_u32_le(hdr);
    uint16_t msg_type = get_u16_le(hdr + 4);
    if (total_len < 8U || total_len - 8U > payload_cap) {
        errno = EPROTO;
        return -1;
    }
    size_t plen = (size_t)(total_len - 8U);
    if (plen > 0 && read_exact_timeout(fd, payload, plen, deadline_ms) < 0)
        return -1;
    *type_out = msg_type;
    *payload_len_out = plen;
    return 0;
}

static void handle_wm_sync(int serial_fd, const char *id, char *rest)
{
    /* Wire constants matching app/gui/libmario-ui/include/gui/protocol.h */
    enum {
        TA_PROTO_HELLO = 1,
        TA_PROTO_HELLO_REPLY = 2,
        TA_PROTO_SYNC_REQUEST = 44,
        TA_PROTO_SYNC_REPLY = 45
    };

    char *timeout_tok = next_token(&rest);
    char *extra = next_token(&rest);
    uint64_t timeout_ms = 2000ULL;
    if (timeout_tok) {
        if (extra || parse_u64(timeout_tok, 10, &timeout_ms) < 0) {
            send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
            return;
        }
    }

    char sock_path[PATH_MAX];
    snprintf(sock_path, sizeof(sock_path), "%s/mario-wm.sock", g_tmp_root);

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, ENAMETOOLONG);
        return;
    }
    strcpy(addr.sun_path, sock_path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        send_fmt(serial_fd, "RES %s NO_WM\n", id);
        return;
    }
    (void)set_cloexec(fd);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        send_fmt(serial_fd, "RES %s NO_WM\n", id);
        return;
    }

    uint64_t deadline = monotonic_ms() + (timeout_ms ? timeout_ms : 2000ULL);
    unsigned char hello[12];
    put_u32_le(hello, 12U);
    put_u16_le(hello + 4, TA_PROTO_HELLO);
    put_u16_le(hello + 6, 0U);
    put_u16_le(hello + 8, 1U);
    put_u16_le(hello + 10, 2U);

    unsigned char sync_req[8];
    put_u32_le(sync_req, 8U);
    put_u16_le(sync_req + 4, TA_PROTO_SYNC_REQUEST);
    put_u16_le(sync_req + 6, 0U);

    if (write_all(fd, hello, sizeof(hello)) < 0 ||
        write_all(fd, sync_req, sizeof(sync_req)) < 0) {
        close(fd);
        send_fmt(serial_fd, "RES %s NO_WM\n", id);
        return;
    }

    unsigned char payload[256];
    uint16_t msg_type = 0;
    size_t plen = 0;
    int got_hello = 0;
    while (!got_hello || msg_type != TA_PROTO_SYNC_REPLY) {
        if (recv_wm_message(fd, &msg_type, payload, sizeof(payload), &plen, deadline) < 0) {
            int err = errno;
            close(fd);
            if (err == ETIMEDOUT)
                send_fmt(serial_fd, "RES %s TIMEOUT\n", id);
            else
                send_fmt(serial_fd, "RES %s NO_WM\n", id);
            return;
        }
        if (msg_type == TA_PROTO_HELLO_REPLY) {
            got_hello = 1;
            continue;
        }
        if (msg_type == TA_PROTO_SYNC_REPLY && plen == 32U) {
            break;
        }
    }
    close(fd);

    uint64_t frame_num = get_u64_le(payload);
    uint32_t win_count = get_u32_le(payload + 8);
    uint32_t focus_id = get_u32_le(payload + 12);
    uint32_t flags = get_u32_le(payload + 16);
    uint32_t page = get_u32_le(payload + 20);
    uint32_t pages = get_u32_le(payload + 24);
    uint32_t slots = get_u32_le(payload + 28);

    send_fmt(serial_fd,
             "RES %s OK frame=%llu windows=%u focus=%u graphics=%u shell=%u page=%u pages=%u slots=%u timeout=%u\n",
             id,
             (unsigned long long)frame_num,
             win_count,
             focus_id,
             (flags & 1U) ? 1U : 0U,
             (flags & 2U) ? 1U : 0U,
             page,
             pages,
             slots,
             (flags & 4U) ? 1U : 0U);
}

static void dispatch_line(int serial_fd, char *line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n'))
        line[--len] = '\0';
    if (len == 0)
        return;

    char *cursor = line;
    char *req = next_token(&cursor);
    char *id = next_token(&cursor);
    char *op = next_token(&cursor);

    if (!req || strcmp(req, "REQ") != 0 || !id || !op)
        return;

    if (strcmp(op, "PING") == 0) {
        if (next_token(&cursor) != NULL) {
            send_fmt(serial_fd, "RES %s ERR %d\n", id, EINVAL);
            return;
        }
        send_fmt(serial_fd, "RES %s OK pid=%d\n", id, (int)getpid());
    } else if (strcmp(op, "EXEC") == 0) {
        handle_exec(serial_fd, id, cursor);
    } else if (strcmp(op, "WAIT_FILE") == 0) {
        handle_wait_file(serial_fd, id, cursor);
    } else if (strcmp(op, "WAIT_FILE_TEXT") == 0) {
        handle_wait_file_text(serial_fd, id, cursor);
    } else if (strcmp(op, "READ_FILE") == 0) {
        handle_read_file(serial_fd, id, cursor);
    } else if (strcmp(op, "WRITE_FILE") == 0) {
        handle_write_file(serial_fd, id, cursor);
    } else if (strcmp(op, "RESET") == 0) {
        handle_reset(serial_fd, id, cursor);
    } else if (strcmp(op, "WM_SYNC") == 0) {
        handle_wm_sync(serial_fd, id, cursor);
    } else {
        send_fmt(serial_fd, "RES %s ERR %d\n", id, ENOSYS);
    }
}

static int open_and_configure_serial(const char *dev_path)
{
    int open_flags = O_RDWR | O_NOCTTY;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int fd = open(dev_path, open_flags);
    if (fd < 0)
        return -1;
    if (set_cloexec(fd) < 0) {
        close(fd);
        return -1;
    }

    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        tio.c_cflag |= (CREAD | CLOCAL | CS8);
        tio.c_cc[VMIN] = 1;
        tio.c_cc[VTIME] = 0;
        (void)tcsetattr(fd, TCSANOW, &tio);
    }
    return fd;
}

int main(int argc, char **argv)
{
    const char *dev_path = (argc > 1 && argv[1][0]) ? argv[1] : DEFAULT_SERIAL_DEVICE;
    const char *env_proc = getenv("TEST_AGENT_PROC_ROOT");
    const char *env_tmp = getenv("TEST_AGENT_TMP_ROOT");
    const char *env_shell = getenv("TEST_AGENT_SHELL");

    if (env_proc && env_proc[0])
        g_proc_root = env_proc;
    if (env_tmp && env_tmp[0])
        g_tmp_root = env_tmp;
    if (env_shell && env_shell[0])
        g_shell_path = env_shell;
    else if (access(DEFAULT_SHELL_PATH, X_OK) < 0 && access("/bin/sh", X_OK) == 0)
        g_shell_path = "/bin/sh";

    signal(SIGPIPE, SIG_IGN);

    int serial_fd = open_and_configure_serial(dev_path);
    if (serial_fd < 0) {
        fprintf(stderr, "test-agent: open %s failed: %s\n", dev_path, strerror(errno));
        return EXIT_FAILURE;
    }

    if (send_fmt(serial_fd, "READY test-agent v1\n") < 0) {
        fprintf(stderr, "test-agent: initial READY write failed: %s\n", strerror(errno));
        close(serial_fd);
        return EXIT_FAILURE;
    }

    struct byte_buf rx = {0};
    int discard_line = 0;
    unsigned char chunk[4096];

    for (;;) {
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;

        ssize_t n = read(serial_fd, chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                sleep_ms(5U);
                continue;
            }
            fprintf(stderr, "test-agent: read %s failed: %s\n", dev_path, strerror(errno));
            buf_free(&rx);
            close(serial_fd);
            return EXIT_FAILURE;
        }
        if (n == 0) {
            sleep_ms(10U);
            continue;
        }

        size_t offset = 0;
        while (offset < (size_t)n) {
            unsigned char *nl = memchr(chunk + offset, '\n', (size_t)n - offset);
            if (!nl) {
                size_t rem = (size_t)n - offset;
                if (!discard_line) {
                    if (rx.len + rem > MAX_LINE_CAP ||
                        buf_append(&rx, chunk + offset, rem) < 0) {
                        rx.len = 0;
                        discard_line = 1;
                    }
                }
                break;
            }

            size_t seg = (size_t)(nl - (chunk + offset));
            if (!discard_line) {
                if (rx.len + seg > MAX_LINE_CAP ||
                    buf_append(&rx, chunk + offset, seg) < 0 ||
                    buf_append(&rx, "", 1) < 0) {
                    discard_line = 1;
                } else {
                    dispatch_line(serial_fd, (char *)rx.data);
                }
            }
            rx.len = 0;
            discard_line = 0;
            offset += seg + 1;
        }
    }
}
