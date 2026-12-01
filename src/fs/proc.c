#include <fs/fs.h>
#include <fs/proc.h>
#include <fs/dirent.h>
#include <fs/tty/tty.h>

#include <sched.h>
#include <smp.h>
#include <time.h>
#include <version.h>

#include <lib/string.h>

static int proc_readdir(struct inode *, struct file *, void *, filldir_t);
static struct file_operations proc_dir_fops = {
	.readdir = proc_readdir,
};

static struct super_block *proc_sb;

/*
 * procfs inode numbers are synthetic.  The top byte is a node class
 * and the low bytes encode pid/fd where needed.
 */
#define PROC_INO_ROOT	1UL
#define PROC_INO_SELF	2UL
#define PROC_INO_VERSION 3UL
#define PROC_INO_UPTIME	4UL
#define PROC_INO_MOUNTS	5UL
#define PROC_INO_PARTITIONS	6UL
#define PROC_INO_CPUINFO	7UL
#define PROC_INO_STAT	8UL
#define PROC_INO_MEMINFO	9UL
#define PROC_INO_CMDLINE	10UL

#define PROC_INO_PID	0x01000000UL
#define PROC_INO_FD_DIR	0x02000000UL
#define PROC_INO_FD	0x03000000UL
#define PROC_INO_PID_STAT	0x04000000UL
#define PROC_INO_PID_CMDLINE	0x05000000UL
#define PROC_INO_PID_EXE	0x06000000UL
#define PROC_INO_PID_STATUS	0x07000000UL
#define PROC_INO_PID_COMM	0x08000000UL
#define PROC_INO_TASK_DIR	0x09000000UL

#define PROC_INO_TYPE_MASK 0xff000000UL
#define PROC_INO_PID_MASK	0x0000ffffUL
#define PROC_CONTENT_SIZE	768

static unsigned long proc_pid_ino(pid_t pid)
{
	return PROC_INO_PID | ((unsigned long)pid & PROC_INO_PID_MASK);
}

static pid_t proc_ino_pid(unsigned long ino)
{
	return (pid_t)(ino & PROC_INO_PID_MASK);
}

static unsigned long proc_fd_dir_ino(pid_t pid)
{
	return PROC_INO_FD_DIR | ((unsigned long)pid & PROC_INO_PID_MASK);
}

static unsigned long proc_task_dir_ino(pid_t pid)
{
	return PROC_INO_TASK_DIR | ((unsigned long)pid & PROC_INO_PID_MASK);
}

static unsigned long proc_fd_ino(pid_t pid, int fd)
{
	return PROC_INO_FD |
	       (((unsigned long)pid & PROC_INO_PID_MASK) << 8) |
	       ((unsigned long)fd & 0xff);
}

static unsigned long proc_pid_file_ino(unsigned long type, pid_t pid)
{
	return type | ((unsigned long)pid & PROC_INO_PID_MASK);
}

static pid_t proc_fd_ino_pid(unsigned long ino)
{
	return (pid_t)((ino >> 8) & PROC_INO_PID_MASK);
}

static int proc_fd_ino_fd(unsigned long ino)
{
	return (int)(ino & 0xff);
}

static int proc_name_is(char *name, int len, char *want)
{
	int n = strlen(want);

	return len == n && !memcmp(name, want, n);
}

static struct task_struct *proc_find_task_locked(pid_t pid)
{
	struct task_struct *p;

	for_each_task(p) {
		if (p->pid == pid)
			return p;
	}
	return NULL;
}

static struct task_struct *proc_find_task(pid_t pid)
{
	struct task_struct *ret;
	unsigned long flags;

	spin_lock_irqsave(&tasklist_lock, flags);
	ret = proc_find_task_locked(pid);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return ret;
}

static int proc_parse_pid(char *name, int len, pid_t *pid)
{
	int n = 0;

	if (len < 1 || len > 8)
		return 0;
	while (len--) {
		if (*name < '0' || *name > '9')
			return 0;
		n = n * 10 + (*name - '0');
		name++;
	}
	*pid = n;
	return 1;
}

static int proc_parse_fd(char *name, int len, int *fd)
{
	int n = 0;

	if (len < 1 || len > 8)
		return 0;
	while (len--) {
		if (*name < '0' || *name > '9')
			return 0;
		n = n * 10 + (*name - '0');
		name++;
	}
	*fd = n;
	return 1;
}

static mode_t proc_inode_mode(unsigned long ino)
{
	switch (ino) {
	case PROC_INO_SELF:
		return S_IFLNK | 0777;
	case PROC_INO_ROOT:
		return S_IFDIR | 0555;
	case PROC_INO_VERSION:
	case PROC_INO_UPTIME:
	case PROC_INO_MOUNTS:
	case PROC_INO_CMDLINE:
		return S_IFREG | 0444;
	}

	switch (ino & PROC_INO_TYPE_MASK) {
	case PROC_INO_FD:
	case PROC_INO_PID_EXE:
		return S_IFLNK | 0777;
	case PROC_INO_PID_STAT:
	case PROC_INO_PID_CMDLINE:
		return S_IFREG | 0444;
	case PROC_INO_PID:
	case PROC_INO_FD_DIR:
	case PROC_INO_TASK_DIR:
		return S_IFDIR | 0555;
	default:
		return S_IFREG | 0444;
	}
}

static struct inode *proc_alloc_inode(unsigned long ino, int size,
				      struct inode_operations *iop,
				      struct file_operations *fop)
{
	struct inode *inode = get_empty_inode();

	if (!inode)
		return NULL;

	inode->i_dev = proc_sb ? proc_sb->s_dev : 0;
	inode->i_ino = ino;
	inode->i_sb = proc_sb;
	inode->i_rdev = 0;
	inode->i_mount = NULL;
	inode->i_nr_block = 0;
	inode->i_state = 0;
	inode->i_mode = proc_inode_mode(ino);
	inode->i_nlink = S_ISDIR(inode->i_mode) ? 2 : 1;
	inode->i_size = size;
	inode->i_block_size = 512;
	inode->i_op = iop;
	inode->i_fop = fop;
	inode->i_atime = inode->i_mtime = inode->i_ctime = 0;
	return inode;
}

static char proc_task_state(struct task_struct *task)
{
	switch (task->state) {
	case TASK_RUNNING:
		return 'R';
	case TASK_INTERRUPTIBLE:
		return 'S';
	case TASK_UNINTERRUPTIBLE:
		return 'D';
	case TASK_ZOMBIE:
		return 'Z';
	case TASK_STOPPED:
		return 'T';
	default:
		return '?';
	}
}

static int proc_pid_stat_content(pid_t pid, char *buf, size_t size)
{
	struct task_struct *task;
	unsigned long flags;
	unsigned long vm_pages = 0, rss_pages = 0;
	unsigned int threads = 0;
	int n;

	spin_lock_irqsave(&tasklist_lock, flags);
	task = proc_find_task_locked(pid);
	if (!task) {
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return -ENOENT;
	}

	/* CLONE_THREAD siblings share the group leader's tgid. */
	for (struct task_struct *p = &init_task; (p = p->next_task) != &init_task; )
		if (p->tgid == task->tgid)
			threads++;

	if (task->mm) {
		/* Both counters are atomic; avoid taking mm_lock under
		 * tasklist_lock, which would add a new lock-order dependency. */
		vm_pages = atomic_read(&task->mm->vm_pages);
		rss_pages = atomic_read(&task->mm->resident_pages);
	}

	n = sprintkn(buf, size, "%d (%s) %c", task->pid, task->comm,
		     proc_task_state(task));
	n += sprintkn(buf + n, size - n,
		      " %d %d %d %d %d 0 0 0 0 0",
		      task->p_pptr ? task->p_pptr->pid : 0,
		      task->pgrp, task->session,
		      task->tty ? task->tty->dev : 0,
		      task->tty ? task->tty->pgrp : 0);
	n += sprintkn(buf + n, size - n,
		      " %d %d %d %d %d %d %u",
		      (int)task->utime, (int)task->stime,
		      (int)task->utime_children, (int)task->stime_children,
		      task->priority, NZERO - task->priority, threads);
	n += sprintkn(buf + n, size - n,
		      " 0 %u %u %u 0 0 0 0 0 0 0 0 0 0 0 0 0",
		      (unsigned int)task->start_ticks,
		      (unsigned int)(vm_pages * PAGE_SIZE),
		      (unsigned int)rss_pages);
	n += sprintkn(buf + n, size - n, " %d", task->exit_signal);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	n += sprintkn(buf + n, size - n, " 0 0 0 0 0 0 0 0\n");
	return n;
}

static int proc_pid_cmdline_content(pid_t pid, char *buf, size_t size)
{
	struct task_struct *task;
	unsigned long flags;
	int n;

	spin_lock_irqsave(&tasklist_lock, flags);
	task = proc_find_task_locked(pid);
	if (!task) {
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return -ENOENT;
	}
	n = sprintkn(buf, size, "%s", task->comm);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return n;
}

static int proc_blkdev_name(unsigned int major, unsigned int minor,
			    char *buf, size_t size)
{
	if (major == RD_MAJOR)
		return sprintkn(buf, size, "rd%u", minor);
	if (major == HD_MAJOR) {
		unsigned int disk = minor / 17;
		unsigned int part = minor % 17;

		if (!part)
			return sprintkn(buf, size, "hd%c", 'a' + disk);
		return sprintkn(buf, size, "hd%c%u", 'a' + disk, part);
	}
	return -EINVAL;
}

static int proc_mount_source(struct super_block *sb, char *buf, size_t size)
{
	int n;

	if (!sb->s_covered && MAJOR(sb->s_dev) == RD_MAJOR)
		return sprintkn(buf, size, "mariofs");

	if (!sb->s_dev && sb->s_fsname)
		return sprintkn(buf, size, "%s", sb->s_fsname);

	n = sprintkn(buf, size, "/dev/");
	if (n < 0 || (size_t)n >= size)
		return n;
	n += proc_blkdev_name(MAJOR(sb->s_dev), MINOR(sb->s_dev),
			      buf + n, size - n);
	return n;
}

static const char *proc_mount_options(struct super_block *sb)
{
	if (sb->s_magic == FAT_SUPER_MAGIC)
		return FAT_SB(sb).readonly ? "ro" : "rw";
	return "rw";
}

static int proc_mount_line(struct super_block *sb, char *buf, size_t size)
{
	char source[64];
	int n;

	n = proc_mount_source(sb, source, sizeof(source));
	if (n < 0)
		return n;
	return sprintkn(buf, size, "%s %s %s %s 0 0\n", source,
			sb->s_mountpoint ? sb->s_mountpoint : "/",
			sb->s_fsname ? sb->s_fsname : "unknown",
			proc_mount_options(sb));
}

static int proc_mounts_content(char *buf, int count, off64_t pos)
{
	int index;
	uint64_t offset = pos;

	for (index = 0;; index++) {
		struct super_block *sb;
		char line[PATH_MAX + 128];
		int len;
		int error;

		error = get_mount_super(index, &sb);
		if (error)
			break;
		len = proc_mount_line(sb, line, sizeof(line));
		if (len < 0)
			continue;
		if (offset < (uint64_t)len) {
			int chunk = MIN((uint64_t)count, (uint64_t)len - offset);

			memcpy_tofs(buf, line + offset, chunk);
			return chunk;
		}
		offset -= len;
	}
	return 0;
}

static int proc_mounts_size(void)
{
	int index;
	int size = 0;

	for (index = 0;; index++) {
		struct super_block *sb;
		char line[PATH_MAX + 128];
		int len;
		int error;

		error = get_mount_super(index, &sb);
		if (error)
			break;
		len = proc_mount_line(sb, line, sizeof(line));
		if (len > 0)
			size += len;
	}
	return size;
}

static int proc_partitions_content(char *buf, size_t size)
{
	unsigned int major;
	unsigned int minor;
	int n;

	n = sprintkn(buf, size, "major minor  #blocks  name\n\n");
	for (major = 1; major <= HD_MAJOR; major += 2) {
		unsigned int max_minor = major == RD_MAJOR ? 6 : 6 * 17;
		char name[16];

		for (minor = 0; minor < max_minor; minor++) {
			struct blkdev_info info;
			dev_t dev = MKDEV(major, minor);
			int name_len;

			if (blkdev_get_info(dev, &info))
				continue;
			name_len = proc_blkdev_name(major, minor, name,
						    sizeof(name));
			if (name_len < 0)
				continue;
			if ((size_t)n + 40 >= size)
				return n;
			n += sprintkn(buf + n, size - n,
				      " %u %u %u %s\n", major, minor,
				      (unsigned int)info.nr *
				      info.sector_size / 1024,
				      name);
		}
	}
	return n;
}

static int proc_cpuinfo_content(char *buf, size_t size)
{
	int n = 0;

	for (int cpu = 0; cpu < nr_cpu_ids; cpu++) {
		int add = sprintkn(buf + n, size - n,
				   "processor\t: %d\n", cpu);
		if (add < 0 || add >= size - n)
			break;
		n += add;
	}
	return n;
}

static int proc_stat_content(char *buf, size_t size)
{
	uint64_t ticks[NR_CPUS][CPU_TICK_COUNT];
	uint64_t totals[CPU_TICK_COUNT] = {0};
	unsigned long online = online_cpu_mask();
	int length;

	for (int cpu = 0; cpu < NR_CPUS; cpu++) {
		if (!(online & (1UL << cpu)))
			continue;
		for (int type = 0; type < CPU_TICK_COUNT; type++) {
			ticks[cpu][type] = read_cpu_ticks(cpu, type);
			totals[type] += ticks[cpu][type];
		}
	}
	length = sprintkn(buf, size, "cpu %llu 0 %llu %llu 0 0 0 0 0 0\n",
			  totals[CPU_TICK_USER], totals[CPU_TICK_SYSTEM],
			  totals[CPU_TICK_IDLE]);
	for (int cpu = 0; cpu < NR_CPUS; cpu++) {
		if (!(online & (1UL << cpu)))
			continue;
		length += sprintkn(buf + length, size - length,
				   "cpu%d %llu 0 %llu %llu 0 0 0 0 0 0\n", cpu,
				   ticks[cpu][CPU_TICK_USER], ticks[cpu][CPU_TICK_SYSTEM],
				   ticks[cpu][CPU_TICK_IDLE]);
	}
	return length;
}

static int proc_meminfo_content(char *buf, size_t size)
{
	struct filemap_stats stats;
	unsigned int total = max_pfn * (PAGE_SIZE / 1024);
	unsigned int free = (unsigned int)get_free_area_size() * (PAGE_SIZE / 1024);

	filemap_get_stats(&stats);
	return sprintkn(buf, size,
			"MemTotal: %u kB\nMemFree: %u kB\nMemAvailable: %u kB\nCached: %u kB\n",
			total, free, free,
			(unsigned int)(stats.cached_pages * (PAGE_SIZE / 1024)));
}

static int proc_file_content(unsigned long ino, char *buf, size_t size)
{
	switch (ino) {
	case PROC_INO_VERSION:
		return sprintkn(buf, size, "%s OS version %s\n",
				MARIO_OS_NAME, MARIO_OS_VERSION);
	case PROC_INO_UPTIME: {
		long up = jiffies / HZ;
		long up_cs = (jiffies % HZ) * 100 / HZ;

		return sprintkn(buf, size, "%d.%s%d 0.00\n",
				(int)up, up_cs < 10 ? "0" : "", (int)up_cs);
	}
	case PROC_INO_PARTITIONS:
		return proc_partitions_content(buf, size);
	case PROC_INO_CPUINFO:
		return proc_cpuinfo_content(buf, size);
	case PROC_INO_STAT:
		return proc_stat_content(buf, size);
	case PROC_INO_MEMINFO:
		return proc_meminfo_content(buf, size);
	case PROC_INO_CMDLINE:
		return sprintkn(buf, size, "%s\n", kernel_cmdline());
	default:
		break;
	}

	if ((ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_STAT)
		return proc_pid_stat_content(proc_ino_pid(ino), buf, size);
	if ((ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_CMDLINE)
		return proc_pid_cmdline_content(proc_ino_pid(ino), buf, size);
	if ((ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_STATUS) {
		struct task_struct *task;
		unsigned long flags;
		int length = -ENOENT;

		spin_lock_irqsave(&tasklist_lock, flags);
		task = proc_find_task_locked(proc_ino_pid(ino));
		if (task) {
			unsigned long vm_pages = 0, rss_pages = 0;
			unsigned int threads = 0;

			/* CLONE_THREAD siblings share the group leader's tgid. */
			for (struct task_struct *p = &init_task; (p = p->next_task) != &init_task; )
				if (p->tgid == task->tgid)
					threads++;
			if (task->mm) {
				/* Both counters are atomic; avoid taking mm_lock
				 * under tasklist_lock. */
				vm_pages = atomic_read(&task->mm->vm_pages);
				rss_pages = atomic_read(&task->mm->resident_pages);
			}
			length = sprintkn(buf, size,
					  "Name:\t%s\nState:\t%c\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\n"
					  "Uid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\n"
					  "VmSize:\t%u kB\nVmRSS:\t%u kB\nThreads:\t%u\n"
					  "NetRxBytes:\t%llu\nNetTxBytes:\t%llu\n",
					  task->comm, proc_task_state(task), task->tgid, task->pid,
					  task->p_pptr ? task->p_pptr->pid : 0,
					  (unsigned int)(vm_pages * (PAGE_SIZE / 1024)),
					  (unsigned int)(rss_pages * (PAGE_SIZE / 1024)),
					  threads,
					  (unsigned long long)task->net_rx_bytes,
					  (unsigned long long)task->net_tx_bytes);
		}
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return length;
	}
	if ((ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_COMM) {
		struct task_struct *task;
		unsigned long flags;
		int length;

		spin_lock_irqsave(&tasklist_lock, flags);
		task = proc_find_task_locked(proc_ino_pid(ino));
		length = task ? sprintkn(buf, size, "%s\n", task->comm) : -ENOENT;
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return length;
	}

	return -EINVAL;
}

static int proc_file_read(struct inode *inode, struct file *file,
			  char *buf, int count)
{
	char content[PROC_CONTENT_SIZE];
	int size;

	if (inode->i_ino == PROC_INO_MOUNTS) {
		int n = proc_mounts_content(buf, count, file->f_pos);

		if (n < 0)
			return n;
		file->f_pos += n;
		return n;
	}

	size = proc_file_content(inode->i_ino, content, sizeof(content));

	if (size < 0)
		return size;
	if (file->f_pos >= size)
		return 0;
	if (count > size - file->f_pos)
		count = size - file->f_pos;
	memcpy_tofs(buf, content + file->f_pos, count);
	file->f_pos += count;
	return count;
}

static struct file_operations proc_file_fops = {
	.read = proc_file_read,
};

static int proc_link_target(unsigned long ino, char *buf, size_t size)
{
	if (ino == PROC_INO_SELF)
		return sprintkn(buf, size, "/proc/%d", current->pid);

	if ((ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_EXE) {
		struct task_struct *task;
		unsigned long flags;
		int n;

		spin_lock_irqsave(&tasklist_lock, flags);
		task = proc_find_task_locked(proc_ino_pid(ino));
		if (!task) {
			spin_unlock_irqrestore(&tasklist_lock, flags);
			return -ENOENT;
		}
		n = sprintkn(buf, size, "/bin/%s", task->comm);
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return n;
	}

	if ((ino & PROC_INO_TYPE_MASK) != PROC_INO_FD)
		return -EINVAL;

	pid_t pid = proc_fd_ino_pid(ino);
	int fd = proc_fd_ino_fd(ino);
	struct task_struct *task = proc_find_task(pid);
	if (!task)
		return -ENOENT;
	if (fd >= NR_OPEN)
		return -ENOENT;

	struct file *file = task->files->fd[fd];
	if (!file || !file->f_inode)
		return -ENOENT;

	struct inode *inode = file->f_inode;
	if (S_ISCHR(inode->i_mode)) {
		dev_t dev = inode->i_rdev;
		unsigned int major = MAJOR(dev);
		unsigned int minor = MINOR(dev);

		if (major == MEM_MAJOR) {
			if (minor == MEM_MINOR_ZERO)
				return sprintkn(buf, size, "/dev/zero");
			if (minor == MEM_MINOR_NULL)
				return sprintkn(buf, size, "/dev/null");
			if (minor == MEM_MINOR_FULL)
				return sprintkn(buf, size, "/dev/full");
			if (minor == MEM_MINOR_URANDOM)
				return sprintkn(buf, size, "/dev/urandom");
			if (minor == MEM_MINOR_RANDOM)
				return sprintkn(buf, size, "/dev/random");
			if (minor == MEM_MINOR_KMSG)
				return sprintkn(buf, size, "/dev/kmsg");
		}
		if (major == TTY_MAJOR) {
			if (minor == TTY_MINOR)
				return sprintkn(buf, size, "/dev/tty");
			if (minor == SYSTEM_CONSOLE_MINOR)
				return sprintkn(buf, size, "/dev/console");
			if (minor == TTY_MINOR_0)
				return sprintkn(buf, size, "/dev/tty0");
			if (TTY_MINOR_1 <= minor &&
			    minor < TTY_MINOR_1 + NUM_CONSOLE)
				return sprintkn(buf, size, "/dev/tty%d",
						minor - TTY_MINOR_1 + 1);
			if (SERIAL_MINOR_0 <= minor &&
			    minor < SERIAL_MINOR_0 + NUM_SERIAL)
				return sprintkn(buf, size, "/dev/ttyS%d",
						minor - SERIAL_MINOR_0);
		}
		if (major == PTY_MAJOR) {
			if (minor == PTMX_MINOR)
				return sprintkn(buf, size, "/dev/ptmx");
			if (minor < NR_PTYS)
				return sprintkn(buf, size, "/dev/pts/%u",
						minor);
		}
	}

	if (S_ISREG(inode->i_mode))
		return sprintkn(buf, size, "/%s", MARIO_INODE_NAME(inode));

	return sprintkn(buf, size, "anon_inode:[%u]",
			(unsigned int)inode->i_ino);
}

static int proc_readlink(struct inode *inode, char *buf, int count)
{
	char target[64];
	int size = proc_link_target(inode->i_ino, target, sizeof(target));

	if (size < 0) {
		iput(inode);
		return size;
	}

	memcpy_tofs(buf, target, MIN(count, size));
	iput(inode);
	return size;
}

static int proc_follow_link(struct inode *dir, struct inode *inode,
			    int flags, mode_t mode, struct inode **res_inode)
{
	*res_inode = NULL;
	if (!dir) {
		dir = current->fs->root;
		iref(dir);
	}
	if (!inode) {
		iput(dir);
		return -ENOENT;
	}
	if (!S_ISLNK(inode->i_mode)) {
		iput(dir);
		*res_inode = inode;
		return 0;
	}
	if (current->link_count > MAX_LINK_COUNT) {
		iput(dir);
		iput(inode);
		return -ELOOP;
	}

	char target[64];
	int size = proc_link_target(inode->i_ino, target, sizeof(target));
	if (size < 0) {
		iput(dir);
		iput(inode);
		return size;
	}

	iput(inode);
	current->link_count++;
	int error = open_namei(target, flags, mode, res_inode, dir);
	current->link_count--;
	return error;
}

static struct inode_operations proc_link_iops = {
	.readlink = proc_readlink,
	.follow_link = proc_follow_link,
};

static struct inode *proc_make_file(unsigned long ino)
{
	char content[PROC_CONTENT_SIZE];
	int size;

	if (ino == PROC_INO_MOUNTS)
		size = proc_mounts_size();
	else
		size = proc_file_content(ino, content, sizeof(content));
	if (size < 0)
		return NULL;
	return proc_alloc_inode(ino, size, NULL, &proc_file_fops);
}

static struct inode *proc_make_link(unsigned long ino)
{
	char target[64];
	int size = proc_link_target(ino, target, sizeof(target));

	if (size < 0)
		return NULL;
	return proc_alloc_inode(ino, size, &proc_link_iops, NULL);
}

static struct inode *proc_make_dir(unsigned long ino)
{
	return proc_alloc_inode(ino, 0, &proc_dir_iops, &proc_dir_fops);
}

static int proc_lookup_child(unsigned long dir_ino, char *name, int len,
			     struct inode **res)
{
	*res = NULL;

	if (dir_ino == PROC_INO_ROOT) {
		if (proc_name_is(name, len, "self"))
			*res = proc_make_link(PROC_INO_SELF);
		else if (proc_name_is(name, len, "version"))
			*res = proc_make_file(PROC_INO_VERSION);
		else if (proc_name_is(name, len, "uptime"))
			*res = proc_make_file(PROC_INO_UPTIME);
		else if (proc_name_is(name, len, "mounts"))
			*res = proc_make_file(PROC_INO_MOUNTS);
		else if (proc_name_is(name, len, "partitions"))
			*res = proc_make_file(PROC_INO_PARTITIONS);
		else if (proc_name_is(name, len, "cpuinfo"))
			*res = proc_make_file(PROC_INO_CPUINFO);
		else if (proc_name_is(name, len, "stat"))
			*res = proc_make_file(PROC_INO_STAT);
		else if (proc_name_is(name, len, "meminfo"))
			*res = proc_make_file(PROC_INO_MEMINFO);
		else if (proc_name_is(name, len, "cmdline"))
			*res = proc_make_file(PROC_INO_CMDLINE);
		else {
			pid_t pid;
			if (proc_parse_pid(name, len, &pid) &&
			    proc_find_task(pid))
				*res = proc_make_dir(proc_pid_ino(pid));
		}
		return *res ? 0 : -ENOENT;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID) {
		pid_t pid = proc_ino_pid(dir_ino);
		if (proc_name_is(name, len, "fd"))
			*res = proc_make_dir(proc_fd_dir_ino(pid));
		else if (proc_name_is(name, len, "task") &&
			 proc_find_task(pid))
			*res = proc_make_dir(proc_task_dir_ino(pid));
		else if (proc_name_is(name, len, "stat"))
			*res = proc_make_file(proc_pid_file_ino(PROC_INO_PID_STAT, pid));
		else if (proc_name_is(name, len, "status"))
			*res = proc_make_file(proc_pid_file_ino(PROC_INO_PID_STATUS, pid));
		else if (proc_name_is(name, len, "comm"))
			*res = proc_make_file(proc_pid_file_ino(PROC_INO_PID_COMM, pid));
		else if (proc_name_is(name, len, "cmdline"))
			*res = proc_make_file(proc_pid_file_ino(PROC_INO_PID_CMDLINE, pid));
		else if (proc_name_is(name, len, "exe"))
			*res = proc_make_link(proc_pid_file_ino(PROC_INO_PID_EXE, pid));
		return *res ? 0 : -ENOENT;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_TASK_DIR) {
		pid_t tgid = proc_ino_pid(dir_ino);
		pid_t tid;
		unsigned long flags;
		int exists = 0;

		if (proc_parse_pid(name, len, &tid)) {
			struct task_struct *task;

			spin_lock_irqsave(&tasklist_lock, flags);
			task = proc_find_task_locked(tid);
			if (task && task->tgid == tgid)
				exists = 1;
			spin_unlock_irqrestore(&tasklist_lock, flags);
		}
		if (exists)
			*res = proc_make_dir(proc_pid_ino(tid));
		return *res ? 0 : -ENOENT;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_FD_DIR) {
		pid_t pid = proc_ino_pid(dir_ino);
		unsigned long flags;
		int fd = -1;
		int exists = 0;

		if (proc_parse_fd(name, len, &fd)) {
			struct task_struct *task;

			spin_lock_irqsave(&tasklist_lock, flags);
			task = proc_find_task_locked(pid);
			if (task && fd < NR_OPEN && task->files->fd[fd] &&
			    task->files->fd[fd]->f_inode)
				exists = 1;
			spin_unlock_irqrestore(&tasklist_lock, flags);
		}
		if (exists)
			*res = proc_make_link(proc_fd_ino(pid, fd));
		return *res ? 0 : -ENOENT;
	}

	return -ENOTDIR;
}

static int proc_parent(unsigned long dir_ino, struct inode **res)
{
	*res = NULL;

	if (dir_ino == PROC_INO_ROOT) {
		if (!proc_sb || !proc_sb->s_covered)
			return -ENOENT;
		*res = proc_sb->s_covered;
		iref(*res);
		return 0;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID) {
		*res = proc_make_dir(PROC_INO_ROOT);
		return *res ? 0 : -ENOMEM;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_FD_DIR) {
		pid_t pid = proc_ino_pid(dir_ino);
		*res = proc_make_dir(proc_pid_ino(pid));
		return *res ? 0 : -ENOMEM;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_TASK_DIR) {
		pid_t pid = proc_ino_pid(dir_ino);
		*res = proc_make_dir(proc_pid_ino(pid));
		return *res ? 0 : -ENOMEM;
	}

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_STAT ||
	    (dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_CMDLINE ||
	    (dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID_EXE) {
		pid_t pid = proc_ino_pid(dir_ino);
		*res = proc_make_dir(proc_pid_ino(pid));
		return *res ? 0 : -ENOMEM;
	}

	return -ENOENT;
}

static int proc_lookup(struct inode *dir, char *name, int len,
		       struct inode **res)
{
	int error;

	*res = NULL;
	if (!dir)
		return -ENOENT;
	if (!S_ISDIR(dir->i_mode)) {
		iput(dir);
		return -ENOENT;
	}

	if (len == 1 && name[0] == '.') {
		*res = dir;
		return 0;
	}

	if (len == 2 && name[0] == '.' && name[1] == '.') {
		error = proc_parent(dir->i_ino, res);
		iput(dir);
		return error;
	}

	error = proc_lookup_child(dir->i_ino, name, len, res);
	iput(dir);
	return error;
}

struct inode_operations proc_dir_iops = {
	.lookup = proc_lookup,
};

static int proc_root_entry(int index, char *name, size_t size, ino_t *ino,
			   unsigned char *type)
{
	struct task_struct *task;

	switch (index) {
	case 0:
		sprintkn(name, size, "%s", "self");
		*ino = PROC_INO_SELF;
		*type = DT_LNK;
		return 0;
	case 1:
		sprintkn(name, size, "%s", "version");
		*ino = PROC_INO_VERSION;
		*type = DT_REG;
		return 0;
	case 2:
		sprintkn(name, size, "%s", "uptime");
		*ino = PROC_INO_UPTIME;
		*type = DT_REG;
		return 0;
	case 3:
		sprintkn(name, size, "%s", "mounts");
		*ino = PROC_INO_MOUNTS;
		*type = DT_REG;
		return 0;
	case 4:
		sprintkn(name, size, "%s", "partitions");
		*ino = PROC_INO_PARTITIONS;
		*type = DT_REG;
		return 0;
	case 5:
		sprintkn(name, size, "%s", "cpuinfo");
		*ino = PROC_INO_CPUINFO;
		*type = DT_REG;
		return 0;
	case 6:
		sprintkn(name, size, "%s", "stat");
		*ino = PROC_INO_STAT;
		*type = DT_REG;
		return 0;
	case 7:
		sprintkn(name, size, "%s", "meminfo");
		*ino = PROC_INO_MEMINFO;
		*type = DT_REG;
		return 0;
	case 8:
		sprintkn(name, size, "%s", "cmdline");
		*ino = PROC_INO_CMDLINE;
		*type = DT_REG;
		return 0;
	default:
		index -= 9;
		{
			unsigned long flags;
			int ret = -ENOENT;

			spin_lock_irqsave(&tasklist_lock, flags);
			for_each_task(task) {
				if (task->pid != task->tgid)
					continue;
				if (index-- == 0) {
					sprintkn(name, size, "%d", task->pid);
					*ino = proc_pid_ino(task->pid);
					*type = DT_DIR;
					ret = 0;
					break;
				}
			}
			spin_unlock_irqrestore(&tasklist_lock, flags);
			return ret;
		}
	}
}

static int proc_pid_entry(pid_t pid, int index, char *name, size_t size,
			  ino_t *ino, unsigned char *type)
{
	switch (index) {
	case 0:
		sprintkn(name, size, "%s", "cmdline");
		*ino = proc_pid_file_ino(PROC_INO_PID_CMDLINE, pid);
		*type = DT_REG;
		return 0;
	case 1:
		sprintkn(name, size, "%s", "exe");
		*ino = proc_pid_file_ino(PROC_INO_PID_EXE, pid);
		*type = DT_LNK;
		return 0;
	case 2:
		sprintkn(name, size, "%s", "fd");
		*ino = proc_fd_dir_ino(pid);
		*type = DT_DIR;
		return 0;
	case 3:
		sprintkn(name, size, "%s", "stat");
		*ino = proc_pid_file_ino(PROC_INO_PID_STAT, pid);
		*type = DT_REG;
		return 0;
	case 4:
		sprintkn(name, size, "%s", "status");
		*ino = proc_pid_file_ino(PROC_INO_PID_STATUS, pid);
		*type = DT_REG;
		return 0;
	case 5:
		sprintkn(name, size, "%s", "comm");
		*ino = proc_pid_file_ino(PROC_INO_PID_COMM, pid);
		*type = DT_REG;
		return 0;
	case 6:
		sprintkn(name, size, "%s", "task");
		*ino = proc_task_dir_ino(pid);
		*type = DT_DIR;
		return 0;
	default:
		return -ENOENT;
	}
}

static int proc_fd_dir_entry(pid_t pid, int index, char *name, size_t size,
			     ino_t *ino, unsigned char *type)
{
	struct task_struct *task;
	unsigned long flags;
	int seen = 0;
	int fd;

	spin_lock_irqsave(&tasklist_lock, flags);
	task = proc_find_task_locked(pid);
	if (!task) {
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return -ENOENT;
	}

	for (fd = 0; fd < NR_OPEN; fd++) {
		if (!task->files->fd[fd])
			continue;
		if (seen++ == index) {
			sprintkn(name, size, "%d", fd);
			*ino = proc_fd_ino(pid, fd);
			*type = DT_LNK;
			spin_unlock_irqrestore(&tasklist_lock, flags);
			return 0;
		}
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return -ENOENT;
}

static int proc_task_dir_entry(pid_t tgid, int index, char *name, size_t size,
			       ino_t *ino, unsigned char *type)
{
	struct task_struct *task;
	unsigned long flags;
	int seen = 0;

	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(task) {
		if (task->tgid != tgid)
			continue;
		if (seen++ == index) {
			sprintkn(name, size, "%d", task->pid);
			*ino = proc_pid_ino(task->pid);
			*type = DT_DIR;
			spin_unlock_irqrestore(&tasklist_lock, flags);
			return 0;
		}
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return -ENOENT;
}

static int proc_get_entry(unsigned long dir_ino, int index, char *name,
			  size_t size, ino_t *ino, unsigned char *type)
{
	if (dir_ino == PROC_INO_ROOT)
		return proc_root_entry(index, name, size, ino, type);

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_PID)
		return proc_pid_entry(proc_ino_pid(dir_ino), index, name,
				      size, ino, type);

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_FD_DIR)
		return proc_fd_dir_entry(proc_ino_pid(dir_ino), index, name,
					 size, ino, type);

	if ((dir_ino & PROC_INO_TYPE_MASK) == PROC_INO_TASK_DIR)
		return proc_task_dir_entry(proc_ino_pid(dir_ino), index, name,
					   size, ino, type);

	return -ENOTDIR;
}

static int proc_readdir(struct inode *dir, struct file *file, void *dirent,
			filldir_t fn)
{
	char name[16];
	ino_t ino;
	unsigned char type;
	int index = file->f_pos;

	if (proc_get_entry(dir->i_ino, index, name, sizeof(name),
			   &ino, &type))
		return 0;

	if (fn(dirent, name, strlen(name), index, ino, type))
		return 0;

	file->f_pos = index + 1;
	return 0;
}

struct inode *proc_get_root(void)
{
	if (!proc_sb || !proc_sb->s_mounted)
		return NULL;
	iref(proc_sb->s_mounted);
	return proc_sb->s_mounted;
}

static struct super_operations proc_sops;

static struct super_block *proc_read_super(struct super_block *sb)
{
	proc_sb = sb;
	sb->s_magic = PROC_SUPER_MAGIC;
	sb->s_block_size = 512;
	sb->s_op = &proc_sops;
	sb->s_mounted = proc_make_dir(PROC_INO_ROOT);
	if (!sb->s_mounted)
		return NULL;
	sb->s_mounted->i_sb = sb;
	return sb;
}

struct file_system_type proc = {
	.read_super = proc_read_super,
	.list = LIST_HEAD_INIT(proc.list),
	.name = "proc",
	.fs_flags = FS_NODEV,
};
