#include <fs/fs.h>
#include <fs/chrdev.h>
#include <fs/ioctl.h>
#include <fs/pty.h>
#include <fs/tty/tty.h>

#include <misc.h>
#include <mm/kmalloc.h>
#include <mm/uaccess.h>

#define FMODE_PTY_MASTER 0x100

enum pty_state {
	PTY_FREE,
	PTY_ALLOCATED,
};

struct pty_pair {
	struct tty_struct tty;
	struct ring_buffer output;
	wait_queue_t master_read_wait;
	spinlock_t lock;
	enum pty_state state;
	int number;
	int master_open;
	int slave_open;
	int slave_locked;
};

static struct pty_pair ptys[NR_PTYS];
static spinlock_t pty_lock = SPINLOCK_UNLOCKED;

static struct pty_pair *tty_to_pty(struct tty_struct *tty)
{
	return (struct pty_pair *)tty;
}

static struct tty_struct *pty_lookup(dev_t minor)
{
	return &ptys[minor].tty;
}

static int pty_write(struct tty_struct *tty, const char *buf, int count)
{
	struct pty_pair *pty = tty_to_pty(tty);
	unsigned long flags;
	int n;

	spin_lock_irqsave(&pty->lock, flags);
	if (!pty->master_open) {
		spin_unlock_irqrestore(&pty->lock, flags);
		return -EIO;
	}
	n = ring_buffer_write(&pty->output, buf, count, 0);
	if (n)
		wake_up_interruptible(&pty->master_read_wait);
	spin_unlock_irqrestore(&pty->lock, flags);
	return n;
}

int pty_wait_write_space(struct tty_struct *tty)
{
	struct pty_pair *pty = tty_to_pty(tty);

	/* sleep_on must preserve the enabled IRQ state across its schedule(). */
	spin_lock(&pty->lock);
	if (current->signal & ~current->blocked) {
		spin_unlock(&pty->lock);
		return -ERESTARTSYS;
	}
	if (pty->master_open && !ring_buffer_space(&pty->output)) {
		/* Register before dropping the lock used by the reader's wakeup. */
		sleep_on(&pty->tty.wait_write, TASK_INTERRUPTIBLE, &pty->lock);
		if (current->signal & ~current->blocked)
			return -ERESTARTSYS;
		return 0;
	}
	spin_unlock(&pty->lock);
	return 0;
}

static int pty_bind_slave(struct tty_struct *tty, struct file *f)
{
	struct pty_pair *pty = tty_to_pty(tty);
	unsigned long flags;

	spin_lock_irqsave(&pty->lock, flags);
	if (pty->state != PTY_ALLOCATED || !pty->master_open ||
	    pty->slave_locked) {
		spin_unlock_irqrestore(&pty->lock, flags);
		return -EIO;
	}
	pty->slave_open++;
	spin_lock(&tty->lock);
	tty->count++;
	spin_unlock(&tty->lock);
	spin_unlock_irqrestore(&pty->lock, flags);

	f->f_op = tty->driver->fops;
	f->private_data = tty;
	tty_try_set_controlling(tty, f->f_flags & O_NOCTTY);
	return 0;
}

static int pty_dup_open(struct file *f)
{
	struct pty_pair *pty;
	unsigned long flags;

	if (f->f_mode & FMODE_PTY_MASTER) {
		pty = f->private_data;
		spin_lock_irqsave(&pty->lock, flags);
		if (pty->state != PTY_ALLOCATED || !pty->master_open) {
			spin_unlock_irqrestore(&pty->lock, flags);
			return -EIO;
		}
		pty->master_open++;
		spin_unlock_irqrestore(&pty->lock, flags);
		return 0;
	}

	pty = tty_to_pty(f->private_data);
	spin_lock_irqsave(&pty->lock, flags);
	if (pty->state != PTY_ALLOCATED) {
		spin_unlock_irqrestore(&pty->lock, flags);
		return -EIO;
	}
	pty->slave_open++;
	spin_lock(&pty->tty.lock);
	pty->tty.count++;
	spin_unlock(&pty->tty.lock);
	spin_unlock_irqrestore(&pty->lock, flags);
	return 0;
}

static int pty_master_open(struct file *f)
{
	struct pty_pair *pty = NULL;
	unsigned long flags;

	spin_lock_irqsave(&pty_lock, flags);
	for (int i = 0; i < NR_PTYS; i++) {
		if (ptys[i].state == PTY_FREE) {
			pty = &ptys[i];
			pty->state = PTY_ALLOCATED;
			break;
		}
	}
	spin_unlock_irqrestore(&pty_lock, flags);
	if (!pty)
		return -ENOSPC;

	spin_lock_irqsave(&pty->lock, flags);
	pty->master_open = 1;
	pty->slave_open = 0;
	pty->slave_locked = 1;
	ring_buffer_clear(&pty->output);
	spin_lock(&pty->tty.lock);
	ring_buffer_clear(&pty->tty.read_buf);
	pty->tty.termios = default_termios;
	pty->tty.session = 0;
	pty->tty.pgrp = 0;
	pty->tty.count = 1;
	pty->tty.hung_up = 0;
	spin_unlock(&pty->tty.lock);
	spin_unlock_irqrestore(&pty->lock, flags);

	f->private_data = pty;
	f->f_mode |= FMODE_PTY_MASTER;
	return 0;
}

static int pty_open(struct inode *i, struct file *f)
{
	unsigned int minor = MINOR(i->i_rdev);
	struct tty_struct *tty;

	if (f->private_data)
		return pty_dup_open(f);
	if (minor == PTMX_MINOR)
		return pty_master_open(f);
	if (minor >= NR_PTYS)
		return -ENXIO;
	if (get_tty(i->i_rdev, &tty))
		return -ENXIO;
	return pty_bind_slave(tty, f);
}

static int pty_master_read(struct inode *i, struct file *f, char *buf, int count)
{
	struct pty_pair *pty = f->private_data;
	char *staging;
	size_t stage;
	unsigned long flags;
	int n;
	int slave_open;

	if (count <= 0)
		return 0;
	/*
	 * Stage the PTY output in kernel memory so the user copy can happen
	 * after pty->lock is released.
	 */
	stage = (unsigned int)count > PAGE_SIZE ? PAGE_SIZE :
		(unsigned int)count;
	staging = kmalloc(stage);
	if (!staging)
		return -ENOMEM;

	for (;;) {
		spin_lock_irqsave(&pty->lock, flags);
		if (!ring_buffer_empty(&pty->output)) {
			n = ring_buffer_read(&pty->output, staging, stage, 0);
			wake_up_interruptible(&pty->tty.wait_write);
			wake_up_interruptible(&pty->master_read_wait);
			spin_unlock_irqrestore(&pty->lock, flags);
			/* No spinlock is held here; a page fault can safely sleep. */
			if (n > 0)
				memcpy_tofs(buf, staging, n);
			kfree(staging);
			return n;
		}
		slave_open = pty->slave_open;
		spin_unlock_irqrestore(&pty->lock, flags);
		if (!slave_open) {
			kfree(staging);
			return -EIO;
		}
		if (f->f_flags & O_NONBLOCK) {
			kfree(staging);
			return -EAGAIN;
		}
		if (current->signal & ~current->blocked) {
			kfree(staging);
			return -ERESTARTSYS;
		}
		sleep_on(&pty->master_read_wait, TASK_INTERRUPTIBLE, NULL);
	}
}

static int pty_master_write(struct inode *i, struct file *f, char *buf, int count)
{
	struct pty_pair *pty = f->private_data;

	for (int i = 0; i < count; i++) {
		unsigned char ch = get_fs_byte(buf + i);
		unsigned long flags;
		pid_t signal_pgrp;
		int signal;
		int wake_read;
		int output_full;
		int err;

		for (;;) {
			spin_lock_irqsave(&pty->lock, flags);
			if (!pty->slave_open) {
				spin_unlock_irqrestore(&pty->lock, flags);
				return i ? i : -EIO;
			}
			err = tty_receive_c_atomic(&pty->tty, ch,
						   &pty->output, &output_full,
						   &wake_read, &signal_pgrp, &signal);
			spin_unlock_irqrestore(&pty->lock, flags);
			if (!err) {
				if (wake_read)
					wake_up_interruptible(&pty->tty.wait_read);
				wake_up_interruptible(&pty->master_read_wait);
				if (signal)
					kill_pg(signal_pgrp, signal, 0);
			}
			if (err != -EAGAIN)
				break;
			if (f->f_flags & O_NONBLOCK)
				return i ? i : -EAGAIN;
			if (current->signal & ~current->blocked)
				return i ? i : -ERESTARTSYS;
			sleep_on(output_full ? &pty->master_read_wait :
				 &pty->tty.wait_input, TASK_INTERRUPTIBLE, NULL);
		}
		if (err)
			return i ? i : err;
	}
	return count;
}

static int pty_master_ioctl(struct inode *i, struct file *f, unsigned int cmd,
			    unsigned long arg)
{
	struct pty_pair *pty = f->private_data;
	unsigned long flags;
	int err;

	switch (cmd) {
	case TIOCGPTN:
		err = verify_area(VERIFY_WRITE, (void *)arg, sizeof(int));
		if (err)
			return err;
		put_fs_long(pty->number, (int *)arg);
		return 0;
	case TIOCSPTLCK: {
		int locked;

		err = verify_area(VERIFY_READ, (void *)arg, sizeof(locked));
		if (err)
			return err;
		locked = get_fs_long((int *)arg);
		spin_lock_irqsave(&pty->lock, flags);
		pty->slave_locked = !!locked;
		spin_unlock_irqrestore(&pty->lock, flags);
		return 0;
	}
	case TIOCGWINSZ:
	case TIOCSWINSZ:
		return tty_ioctl_tty(&pty->tty, cmd, arg);
	}
	return -ENOTTY;
}

static int pty_master_poll(struct file *f, struct poll_context *ctx)
{
	struct pty_pair *pty = f->private_data;
	unsigned long flags;
	short mask = 0;

	poll_wait(f, &pty->master_read_wait, ctx);
	poll_wait(f, &pty->tty.wait_input, ctx);
	spin_lock_irqsave(&pty->lock, flags);
	if (!ring_buffer_empty(&pty->output))
		mask |= POLLIN;
	else if (!pty->slave_open)
		mask |= POLLERR | POLLHUP;
	if (pty->slave_open) {
		spin_lock(&pty->tty.lock);
		if (!pty->tty.hung_up && !ring_buffer_full(&pty->tty.read_buf) &&
		    ring_buffer_space(&pty->output) >= 3)
			mask |= POLLOUT;
		spin_unlock(&pty->tty.lock);
	}
	spin_unlock_irqrestore(&pty->lock, flags);
	return mask;
}

static int pty_read(struct inode *i, struct file *f, char *buf, int count)
{
	if (f->f_mode & FMODE_PTY_MASTER)
		return pty_master_read(i, f, buf, count);
	return tty_read(i, f, buf, count);
}

static int pty_write_file(struct inode *i, struct file *f, char *buf, int count)
{
	if (f->f_mode & FMODE_PTY_MASTER)
		return pty_master_write(i, f, buf, count);
	return tty_write(i, f, buf, count);
}

static int pty_ioctl(struct inode *i, struct file *f, unsigned int cmd,
			     unsigned long arg)
{
	if (f->f_mode & FMODE_PTY_MASTER)
		return pty_master_ioctl(i, f, cmd, arg);
	return tty_ioctl(i, f, cmd, arg);
}

static int pty_poll(struct file *f, struct poll_context *ctx)
{
	struct pty_pair *pty;
	unsigned long flags;
	int mask;

	if (f->f_mode & FMODE_PTY_MASTER)
		return pty_master_poll(f, ctx);
	pty = tty_to_pty(f->private_data);
	mask = tty_poll(f, ctx);
	if (!pty)
		return mask;
	poll_wait(f, &pty->tty.wait_write, ctx);
	spin_lock_irqsave(&pty->lock, flags);
	if (!pty->master_open || ring_buffer_space(&pty->output) < 2)
		mask &= ~POLLOUT;
	spin_unlock_irqrestore(&pty->lock, flags);
	return mask;
}

static void pty_release(struct inode *i, struct file *f)
{
	struct pty_pair *pty;
	unsigned long flags;
	int reusable = 0;
	pid_t pgrp = 0;

	if (f->f_mode & FMODE_PTY_MASTER) {
		pty = f->private_data;
		spin_lock_irqsave(&pty->lock, flags);
		assert(pty->master_open > 0);
		pty->master_open--;
		if (!pty->master_open) {
			spin_lock(&pty->tty.lock);
			assert(pty->tty.count > 0);
			pty->tty.count--;
			pty->tty.hung_up = 1;
			ring_buffer_clear(&pty->tty.read_buf);
			pgrp = pty->tty.pgrp;
			spin_unlock(&pty->tty.lock);
			wake_up_interruptible(&pty->tty.wait_read);
			wake_up_interruptible(&pty->tty.wait_write);
			if (!pty->slave_open)
				reusable = 1;
		}
		spin_unlock_irqrestore(&pty->lock, flags);
	} else {
		pty = tty_to_pty(f->private_data);
		spin_lock_irqsave(&pty->lock, flags);
		assert(pty->slave_open > 0);
		pty->slave_open--;
		spin_lock(&pty->tty.lock);
		assert(pty->tty.count > 0);
		pty->tty.count--;
		spin_unlock(&pty->tty.lock);
		if (!pty->slave_open) {
			wake_up_interruptible(&pty->master_read_wait);
			wake_up_interruptible(&pty->tty.wait_input);
		}
		if (!pty->master_open && !pty->slave_open)
			reusable = 1;
		spin_unlock_irqrestore(&pty->lock, flags);
	}
	if (pgrp > 0) {
		kill_pg(pgrp, SIGHUP, 1);
		kill_pg(pgrp, SIGCONT, 1);
	}

	if (reusable) {
		spin_lock_irqsave(&pty_lock, flags);
		pty->state = PTY_FREE;
		spin_unlock_irqrestore(&pty_lock, flags);
	}
}

static int pty_lseek(struct inode *i, struct file *f, off_t offset, int origin)
{
	return -ESPIPE;
}

static struct file_operations pty_fops = {
	.open = pty_open,
	.release = pty_release,
	.lseek = pty_lseek,
	.read = pty_read,
	.write = pty_write_file,
	.ioctl = pty_ioctl,
	.poll = pty_poll,
};

static struct tty_driver pty_driver = {
	.major = PTY_MAJOR,
	.minor = 0,
	.n = NR_PTYS,
	.tty_table = &ptys[0].tty,
	.fops = &pty_fops,
	.lookup = pty_lookup,
	.bind = pty_bind_slave,
	.write = pty_write,
};

void pty_init(void)
{
	for (int i = 0; i < NR_PTYS; i++) {
		struct pty_pair *pty = &ptys[i];

		memset(pty, 0, sizeof(*pty));
		pty->number = i;
		INIT_LOCK(&pty->lock);
		init_wait_queue(&pty->master_read_wait);
		if (ring_buffer_init(&pty->output) ||
		    tty_init_struct(&pty->tty, MKDEV(PTY_MAJOR, i), &pty_driver,
				    24, 80))
			hang("failed to initialize pty");
		pty->tty.initialized = 1;
	}
	register_tty_driver(&pty_driver);
	if (register_chrdev(PTY_MAJOR, &pty_fops))
		hang("failed to register pty device");
}
