#include <fs/fs.h>
#include <fs/chrdev.h>
#include <fs/tty/tty.h>
#include <fs/tty/console.h>
#include <fs/pty.h>

#include <misc.h>

#include <mm/kmalloc.h>
#include <mm/page_alloc.h>
#include <mm/uaccess.h>

struct termios default_termios = {
	.c_cflag = 0,
	.c_iflag = ICRNL,
	/* Match the usual default: background writes are allowed unless TOSTOP is enabled. */
	.c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL,
	.c_oflag = OPOST | ONLCR,
	.c_cc = {
		003, 	// Ctrl-C
		034, 	/* Ctrl-\ */
		0x7f, 	// Delete
		025, 	// Ctrl-U, Ctrl-X
		004, 	// Ctrl-D
		0,
		0,
		0,
		021, 	// Ctrl-Q
		023, 	// Ctrl-S
		032, 	// Ctrl-Z
		000, 	// NUL
	 }
};

int tty_init_struct(struct tty_struct *tty, dev_t dev,
			    struct tty_driver *driver, unsigned int rows,
			    unsigned int cols)
{
	int err;

	memset(tty, 0, sizeof(*tty));
	tty->dev = dev;
	tty->driver = driver;
	if ((err = ring_buffer_init(&tty->read_buf)))
		return err;
	init_wait_queue(&tty->wait_read);
	init_wait_queue(&tty->wait_input);
	init_wait_queue(&tty->wait_write);
	INIT_LOCK(&tty->lock);
	tty->termios = default_termios;
	tty->winsize.ws_col = cols;
	tty->winsize.ws_row = rows;
	return 0;
}

int tty_output_char(struct tty_struct *tty, unsigned char c, char output[2])
{
	unsigned long flags;
	tcflag_t c_oflag;
	int count = 0;

	spin_lock_irqsave(&tty->lock, flags);
	c_oflag = tty->termios.c_oflag;
	spin_unlock_irqrestore(&tty->lock, flags);

	if (c_oflag & OPOST) {
		if (c == '\n' && (c_oflag & ONLCR))
			output[count++] = '\r';
	}
	output[count++] = c;
	return count;
}

int tty_put_c(struct tty_struct *tty, unsigned char c)
{
	char output[2];
	int count;
	int written;

	count = tty_output_char(tty, c, output);
	written = tty->driver->write(tty, output, count);
	if (written < 0)
		return written;
	return written == count ? 0 : -EAGAIN;
}

void tty_put_s(struct tty_struct *tty, char *s)
{
	char c;
	while ((c = *s++))
		tty_put_c(tty, c);
}


int tty_receive_c(struct tty_struct *tty, unsigned char c)
{
	unsigned long flags;
	cc_t c_cc[NCCS];
	tcflag_t c_iflag, c_lflag;

	spin_lock_irqsave(&tty->lock, flags);
	if (!tty->count) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EIO;
	}

	struct ring_buffer *rb = &tty->read_buf;
	int popped = -1;

	int wake = 0;

	c_iflag = tty->termios.c_iflag;
	c_lflag = tty->termios.c_lflag;
	memcpy(c_cc, tty->termios.c_cc, sizeof(c_cc));
	spin_unlock_irqrestore(&tty->lock, flags);

	if (c_lflag & ISIG) {
		if (c == c_cc[VINTR]) {
			kill_pg(tty->pgrp, SIGINT, 0);
			goto tail_1;
		} else if (c == c_cc[VQUIT]) {
			kill_pg(tty->pgrp, SIGQUIT, 0);
			goto tail_1;
		} else if (c == c_cc[VSUSP]) {
			kill_pg(tty->pgrp, SIGTSTP, 0);
			goto tail_1;
		}
	}

	if (c == '\r') {
		if (c_iflag & IGNCR)
			goto tail_2;
		if (c_iflag & ICRNL)
			c = '\n';
	} else if (c == '\n' && (c_iflag & INLCR)) {
		c = '\r';
	}

	if (c_lflag & ICANON) {
		if (c == c_cc[VERASE]) {
			spin_lock_irqsave(&tty->lock, flags);
			popped = ring_buffer_pop(rb);
			spin_unlock_irqrestore(&tty->lock, flags);
			goto tail_1;
		}

		if (c == c_cc[VEOF] || c == '\n' || c == '\r' || c == c_cc[VEOL]) {
			wake = 1;
		}
	} else {
		wake = 1;
	}

	spin_lock_irqsave(&tty->lock, flags);
	if (ring_buffer_full(rb)) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EAGAIN;
	}
	ring_buffer_write(rb, &c, 1, 0);
	spin_unlock_irqrestore(&tty->lock, flags);
tail_1:
	if (c_lflag & ECHO) {
		if (c == c_cc[VERASE] && c_lflag & ECHOE) {
			if (popped != -1)
				tty_put_s(tty, "\b \b");
			goto tail_2;
		}

		if (c_lflag & ECHOCTL) {
			// ASCII control characters (0–31 and 127) other than TAB, NL, and CR are
			// echoed as ^X, where X is the character obtained by adding 0x40 to
			// the control character.
			if (0 <= c && c <= 31 && c != '\t' && c != '\n' && c != '\r') {
				tty_put_c(tty, '^');
				tty_put_c(tty, c + 0x40);
				goto tail_2;
			}
			if (c == 127) {
				tty_put_s(tty, "^?");
				goto tail_2;
			}
		}
		tty_put_c(tty, c);
	}

tail_2:
	if (wake)
		wake_up_interruptible(&tty->wait_read);
	return 0;
}

int tty_receive_c_atomic(struct tty_struct *tty, unsigned char c,
			 struct ring_buffer *output, int *output_full,
			 int *wake_read, pid_t *signal_pgrp, int *signal)
{
	unsigned long flags;
	cc_t c_cc[NCCS];
	tcflag_t c_iflag, c_lflag, c_oflag;
	char echo[3];
	char processed[6];
	int echo_count = 0;
	int processed_count = 0;
	int popped = -1;
	int push = 1;
	int wake = 0;
	int sig = 0;
	pid_t pgrp = 0;

	*output_full = 0;
	*wake_read = 0;
	*signal_pgrp = 0;
	*signal = 0;

	spin_lock_irqsave(&tty->lock, flags);
	if (!tty->count || tty->hung_up) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EIO;
	}
	c_iflag = tty->termios.c_iflag;
	c_lflag = tty->termios.c_lflag;
	c_oflag = tty->termios.c_oflag;
	memcpy(c_cc, tty->termios.c_cc, sizeof(c_cc));

	if (c_lflag & ISIG) {
		if (c == c_cc[VINTR]) {
			sig = SIGINT;
			push = 0;
		} else if (c == c_cc[VQUIT]) {
			sig = SIGQUIT;
			push = 0;
		} else if (c == c_cc[VSUSP]) {
			sig = SIGTSTP;
			push = 0;
		}
	}

	if (!sig) {
		if (c == '\r') {
			if (c_iflag & IGNCR) {
				push = 0;
				c_lflag &= ~ECHO;
			} else if (c_iflag & ICRNL) {
				c = '\n';
			}
		} else if (c == '\n' && (c_iflag & INLCR)) {
			c = '\r';
		}

		if (push && (c_lflag & ICANON) && c == c_cc[VERASE]) {
			popped = ring_buffer_empty(&tty->read_buf) ? -1 :
				 ring_buffer_pop(&tty->read_buf);
			push = 0;
		} else if (push && (c_lflag & ICANON) &&
			   (c == c_cc[VEOF] || c == '\n' || c == '\r' ||
			    c == c_cc[VEOL])) {
			wake = 1;
		} else if (push && !(c_lflag & ICANON)) {
			wake = 1;
		}
	}

	if (push && ring_buffer_full(&tty->read_buf)) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EAGAIN;
	}

	if (c_lflag & ECHO) {
		if (c == c_cc[VERASE] && (c_lflag & ECHOE)) {
			if (popped != -1) {
				echo[echo_count++] = '\b';
				echo[echo_count++] = ' ';
				echo[echo_count++] = '\b';
			}
		} else if ((c_lflag & ECHOCTL) &&
			   ((c <= 31 && c != '\t' && c != '\n' && c != '\r') ||
			    c == 127)) {
			echo[echo_count++] = '^';
			echo[echo_count++] = c == 127 ? '?' : c + 0x40;
		} else {
			echo[echo_count++] = c;
		}
	}
	for (int i = 0; i < echo_count; i++) {
		if ((c_oflag & OPOST) && echo[i] == '\n' && (c_oflag & ONLCR))
			processed[processed_count++] = '\r';
		processed[processed_count++] = echo[i];
	}
	if (ring_buffer_space(output) < processed_count) {
		if (popped != -1)
			ring_buffer_write(&tty->read_buf, &popped, 1, 0);
		spin_unlock_irqrestore(&tty->lock, flags);
		*output_full = 1;
		return -EAGAIN;
	}

	if (push)
		ring_buffer_write(&tty->read_buf, &c, 1, 0);
	if (processed_count)
		ring_buffer_write(output, processed, processed_count, 0);
	if (sig) {
		pgrp = tty->pgrp;
		*signal = sig;
		*signal_pgrp = pgrp;
	}
	spin_unlock_irqrestore(&tty->lock, flags);
	*wake_read = wake;
	return 0;
}

void tty_receive_s(struct tty_struct *tty, char *s)
{
	if (!tty->count)
		return;

	char c;
	while ((c = *s++))
		tty_receive_c(tty, c);
}

static struct tty_driver *tty_drivers = NULL;

void register_tty_driver(struct tty_driver *driver)
{
	driver->next = tty_drivers;
	tty_drivers = driver;
}

int get_tty(dev_t dev, struct tty_struct **tty)
{
	dev_t major = MAJOR(dev);
	dev_t minor = MINOR(dev);

	for (struct tty_driver *p = tty_drivers; p; p = p->next) {
		if (p->major == major &&
		    p->minor <= minor && minor < p->minor + p->n) {
			if (p->lookup)
				*tty = p->lookup(minor);
			else
				*tty = &p->tty_table[minor - p->minor];
			return 0;
		}
	}
	return -EINVAL;
}

int tty_bind_file(struct tty_struct *tty, struct file *f)
{
	unsigned long flags;

	if (tty->driver->bind)
		return tty->driver->bind(tty, f);

	spin_lock_irqsave(&tty->lock, flags);
	if (!tty->initialized) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EINVAL;
	}
	++tty->count;
	spin_unlock_irqrestore(&tty->lock, flags);

	f->f_op = tty->driver->fops;
	f->private_data = tty;
	return 0;
}

int tty_set_controlling(struct tty_struct *tty)
{
	unsigned long flags;

	if (!current->leader)
		return -EPERM;
	if (current->tty && current->tty != tty)
		return -EPERM;

	spin_lock_irqsave(&tty->lock, flags);
	if (tty->session && tty->session != current->session) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EPERM;
	}
	current->tty = tty;
	tty->session = current->session;
	tty->pgrp = current->pgrp;
	spin_unlock_irqrestore(&tty->lock, flags);
	return 0;
}

void tty_try_set_controlling(struct tty_struct *tty, int noctty)
{
	if (!noctty && current->leader && !current->tty && !tty->session)
		tty_set_controlling(tty);
}

void tty_detach_session(struct tty_struct *tty, pid_t session)
{
	struct task_struct *task;
	unsigned long flags;
	pid_t pgrp;

	spin_lock_irqsave(&tty->lock, flags);
	if (tty->session != session) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return;
	}
	pgrp = tty->pgrp;
	tty->session = 0;
	tty->pgrp = 0;
	spin_unlock_irqrestore(&tty->lock, flags);

	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(task) {
		if (task->session == session && task->tty == tty)
			task->tty = NULL;
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);

	if (pgrp > 0) {
		kill_pg(pgrp, SIGHUP, 1);
		kill_pg(pgrp, SIGCONT, 1);
	}
}

int tty_open(struct inode *i, struct file *f)
{
	int noctty = f->f_flags & O_NOCTTY;

	dev_t dev = i->i_rdev;
	dev_t minor = MINOR(dev);

	if (minor == TTY_MINOR) {
		if (!current->tty)
			return -ENXIO;
		dev = current->tty->dev;
	} else if (minor == TTY_MINOR_0) {
		dev = get_fg_console_dev();
	} else if (minor == SYSTEM_CONSOLE_MINOR) {
		dev = MKDEV(TTY_MAJOR, TTY_MINOR_1);
		noctty = 1;
	}
	struct tty_struct *tty = NULL;
	int err = get_tty(dev, &tty);
	if (err)
		return err;

	err = tty_bind_file(tty, f);
	if (err)
		return err;

	tty_try_set_controlling(tty, noctty);
	return 0;
}

int get_n_canon_read(struct ring_buffer *rb, cc_t *c_cc) {
	size_t mask = rb->size - 1;
	size_t p = rb->tail;
	int n = 0;

	if (ring_buffer_full(rb))
		return ring_buffer_avail(rb);

	while (p != rb->head) {
		uint8_t ch = (uint8_t) rb->data[p];

		p = (p + 1) & mask;
		++n;

		if (ch == '\n' || ch == c_cc[VEOF] || ch == c_cc[VEOL])
			return n;
	}
	return 0;
}

// return number of bytes to read
int get_n_read(struct tty_struct *tty)
{
	struct ring_buffer *rb = &tty->read_buf;
	tcflag_t c_lflag = tty->termios.c_lflag;
	cc_t *c_cc = tty->termios.c_cc;

	/* Caller must hold tty->lock. */
	if (c_lflag & ICANON)
		return get_n_canon_read(rb, c_cc);
	else
		return ring_buffer_avail(rb);
}

int tty_read(struct inode *i, struct file *f, char *buf, int count)
{
	struct tty_struct *tty = (struct tty_struct *)f->private_data;
	unsigned long flags;
	char *staging;
	size_t stage_cap;
	cc_t eof;

	(void)i;
	if (!tty)
		return -EIO;
	if (count < 0)
		return -EINVAL;
	if (!count)
		return 0;

	if (current->tty == tty) {
		if (current->pgrp != tty->pgrp) {
			kill_pg(current->pgrp, SIGTTIN, 1);
			return -ERESTARTSYS;
		}
	}

	struct ring_buffer *rb = &tty->read_buf;
	stage_cap = MIN((size_t)count, rb->size);
	staging = kmalloc(stage_cap);
	if (!staging)
		return -ENOMEM;

try:
	if (current->signal & ~current->blocked) {
		kfree(staging);
		return -ERESTARTSYS;
	}

	spin_lock_irqsave(&tty->lock, flags);
	int n = get_n_read(tty);
	if (!n) {
		if (tty->hung_up) {
			spin_unlock_irqrestore(&tty->lock, flags);
			kfree(staging);
			return 0;
		}
		spin_unlock_irqrestore(&tty->lock, flags);
		if (f->f_flags & O_NONBLOCK) {
			kfree(staging);
			return -EAGAIN;
		}
		sleep_on(&tty->wait_read, TASK_INTERRUPTIBLE, NULL);
		goto try;
	}

	n = MIN(n, count);

	int m = ring_buffer_read(rb, staging, n, 0);
	eof = tty->termios.c_cc[VEOF];
	spin_unlock_irqrestore(&tty->lock, flags);
	wake_up_interruptible(&tty->wait_input);
	assert(n == m);

	// Except in the case of EOF, the line delimiter is included in the buffer returned by read(2).
	if ((unsigned char)staging[n - 1] == eof)
		--n;
	if (n > 0)
		memcpy_tofs(buf, staging, n);
	kfree(staging);
	return n;
}

static int tty_check(struct tty_struct *tty)
{
	unsigned long flags;
	int stop = 0;

	if (!tty)
		return -EIO;

	/* Stop a background writer only when the tty has TOSTOP enabled. */
	spin_lock_irqsave(&tty->lock, flags);
	if (tty->hung_up) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return -EIO;
	}
	if (current->tty == tty &&
	    (tty->termios.c_lflag & TOSTOP) &&
	    current->pgrp != tty->pgrp)
		stop = 1;
	spin_unlock_irqrestore(&tty->lock, flags);
	if (stop) {
		kill_pg(current->pgrp, SIGTTOU, 1);
		return -ERESTARTSYS;
	}
	return 0;
}

static int tty_pty_completed_input(const unsigned char *input, int input_count,
				   int output_done, tcflag_t c_oflag)
{
	int consumed = 0;
	int emitted = 0;

	while (consumed < input_count) {
		int width = (c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR) &&
			input[consumed] == '\n' ? 2 : 1;

		if (emitted + width > output_done)
			break;
		emitted += width;
		consumed++;
	}
	return consumed;
}

int tty_write(struct inode *i, struct file *f, char *buf, int count)
{
	struct tty_struct *tty = (struct tty_struct *)f->private_data;
	int err = tty_check(tty);
	if (err)
		return err;
	if (tty->driver->major == PTY_MAJOR) {
		/* Batch PTY bytes to avoid a lock acquisition and wakeup per byte. */
		unsigned char input[256];
		char output[sizeof(input) * 2];
		unsigned long flags;
		tcflag_t c_oflag;
		int written = 0;

		spin_lock_irqsave(&tty->lock, flags);
		c_oflag = tty->termios.c_oflag;
		spin_unlock_irqrestore(&tty->lock, flags);

		while (written < count) {
			int input_count = count - written;
			int output_count = 0;
			int output_done = 0;

			if (input_count > sizeof(input))
				input_count = sizeof(input);
			for (int index = 0; index < input_count; index++) {
				unsigned char c = get_fs_byte(buf + written + index);

				input[index] = c;
				if ((c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR) && c == '\n')
					output[output_count++] = '\r';
				output[output_count++] = c;
			}

			while (output_done < output_count) {
				int n = tty->driver->write(tty, output + output_done,
						   output_count - output_done);

				if (n < 0) {
					int completed = written + tty_pty_completed_input(input,
						input_count, output_done, c_oflag);

					return completed ? completed : n;
				}
				if (n > output_count - output_done)
					hang("tty output driver wrote too much");
				if (n > 0) {
					output_done += n;
					continue;
				}
				if (f->f_flags & O_NONBLOCK) {
					int completed = written + tty_pty_completed_input(input,
						input_count, output_done, c_oflag);

					return completed ? completed : -EAGAIN;
				}
				err = pty_wait_write_space(tty);
				if (err < 0) {
					int completed = written + tty_pty_completed_input(input,
						input_count, output_done, c_oflag);

					return completed ? completed : err;
				}
			}
			written += input_count;
		}
		return count;
	}

	for (int i = 0; i < count; ++i) {
		char output[2];
		unsigned char c = get_fs_byte(buf + i);
		int output_count = tty_output_char(tty, c, output);
		int output_done = 0;

		while (output_done < output_count) {
			int n = tty->driver->write(tty, output + output_done,
						   output_count - output_done);

			if (n < 0)
				return i ? i : n;
			if (n > output_count - output_done)
				hang("tty output driver wrote too much");
			output_done += n;
			if (output_done == output_count)
				break;
			if (f->f_flags & O_NONBLOCK)
				return i ? i : -EAGAIN;
			if (!output_done && (current->signal & ~current->blocked))
				return i ? i : -ERESTARTSYS;
			sleep_on(&tty->wait_write, TASK_INTERRUPTIBLE, NULL);
		}
	}
	return count;
}

static int tty_lseek(struct inode *i, struct file *f, off_t offset, int orig)
{
	return -ESPIPE;
}

static int set_termios(struct tty_struct * tty, unsigned long arg, int opt)
{
	struct termios tmp_termios;
	unsigned long flags;
	int err = verify_area(VERIFY_READ, (void *) arg, sizeof(struct termios));
	if (err)
		return err;
	memcpy_fromfs(&tmp_termios, (struct termios *) arg, sizeof (struct termios));

	spin_lock_irqsave(&tty->lock, flags);
	tty->termios = tmp_termios;
	spin_unlock_irqrestore(&tty->lock, flags);
	return 0;
}

int session_of_pgrp(int pgrp)
{
	struct task_struct *p;
	unsigned long flags;
	int fallback;

	fallback = -1;
	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(p) {
 		if (p->session <= 0)
 			continue;
		if (p->pgrp == pgrp)
			goto found;
		if (p->pid == pgrp)
			fallback = p->session;
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return fallback;

found:
	fallback = p->session;
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return fallback;
}

int tty_ioctl_tty(struct tty_struct *tty, unsigned int cmd, unsigned long arg)
{
	int err = 0;
	int opt = 0;

	if (!tty)
		return -EIO;

	switch (cmd) {
		case TCGETS:
		{
			struct termios tmp;
			unsigned long flags;

			err = verify_area(VERIFY_WRITE, (void *) arg, sizeof (struct termios));
			if (err)
				return err;
			spin_lock_irqsave(&tty->lock, flags);
			tmp = tty->termios;
			spin_unlock_irqrestore(&tty->lock, flags);
			memcpy_tofs((struct termios *) arg, &tmp, sizeof (tmp));
			return 0;
		}
		case TCSETSF: // Allow the output buffer to drain, discard pending input
		case TCSETSW: // Allow the output buffer to drain
		case TCSETS:
			if (current->tty == tty && current->pgrp != tty->pgrp) {
				kill_pg(current->pgrp, SIGTTOU, 1);
				return -ERESTARTSYS;
			}
			return set_termios(tty, arg, opt);
		case TIOCGWINSZ:
		{
			struct winsize ws;
			unsigned long flags;

			err = verify_area(VERIFY_WRITE, (void *) arg, sizeof (struct winsize));
			if (err)
				return err;
			spin_lock_irqsave(&tty->lock, flags);
			ws = tty->winsize;
			spin_unlock_irqrestore(&tty->lock, flags);
			memcpy_tofs((struct winsize *) arg, &ws, sizeof(ws));
			return 0;
		}
		case TIOCSWINSZ: {
			unsigned long flags;
			pid_t pgrp = 0;
			int changed;

			err = verify_area(VERIFY_READ, (void *) arg, sizeof (struct winsize));
			if (err)
				return err;

			struct winsize ws;
			memcpy_fromfs(&ws, (struct winsize *) arg, sizeof (struct winsize));
			spin_lock_irqsave(&tty->lock, flags);
			changed = memcmp(&ws, &tty->winsize, sizeof(ws));
			if (changed) {
				tty->winsize = ws;
				pgrp = tty->pgrp;
			}
			spin_unlock_irqrestore(&tty->lock, flags);
			if (pgrp > 0)
				kill_pg(pgrp, SIGWINCH, 1);
			return 0;
		}
		case TIOCSTI:
			if (current->tty != tty)
				return -EPERM;
			if (current->pgrp != tty->pgrp) {
				kill_pg(current->pgrp, SIGTTOU, 1);
				return -ERESTARTSYS;
			}
			err = verify_area(VERIFY_READ, (void *) arg, 1);
			if (err)
				return err;
			unsigned char ch = get_fs_byte((char *) arg);
			tty_receive_c(tty, ch);
			return 0;
		case TIOCSCTTY:
			return tty_set_controlling(tty);
		case TIOCNOTTY:
			if (current->tty != tty)
				return -ENOTTY;
			tty_detach_session(tty, current->session);
			return 0;
		case TIOCGPGRP:
		{
			pid_t pgrp;
			unsigned long flags;

			if (current->tty != tty)
				return -ENOTTY;
			err = verify_area(VERIFY_WRITE, (void *) arg, sizeof (pid_t));
			if (err)
				return err;
			spin_lock_irqsave(&tty->lock, flags);
			pgrp = tty->pgrp;
			spin_unlock_irqrestore(&tty->lock, flags);
			put_fs_long(pgrp, (pid_t *) arg);
			return 0;
		}
		case TIOCSPGRP:
		{
			unsigned long flags;
			pid_t session;
			pid_t pgrp;

			if (!current->tty ||
			    current->tty != tty)
				return -ENOTTY;
			err = verify_area(VERIFY_READ, (void *)arg, sizeof(pgrp));
			if (err)
				return err;
			spin_lock_irqsave(&tty->lock, flags);
			session = tty->session;
			spin_unlock_irqrestore(&tty->lock, flags);
			if (session != current->session)
				return -ENOTTY;
			pgrp = get_fs_long((pid_t *) arg);
			if (pgrp < 0)
				return -EINVAL;
			if (session_of_pgrp(pgrp) != session)
				return -EPERM;
			spin_lock_irqsave(&tty->lock, flags);
			if (tty->session != session) {
				spin_unlock_irqrestore(&tty->lock, flags);
				return -ENOTTY;
			}
			tty->pgrp = pgrp;
			spin_unlock_irqrestore(&tty->lock, flags);
			return 0;
		}
		case TIOCGSID:
		{
			pid_t session;
			unsigned long flags;

			if (current->tty != tty)
				return -ENOTTY;
			err = verify_area(VERIFY_WRITE, (void *) arg, sizeof (pid_t));
			if (err)
				return err;
			spin_lock_irqsave(&tty->lock, flags);
			session = tty->session;
			spin_unlock_irqrestore(&tty->lock, flags);
			put_fs_long(session, (pid_t *) arg);
			return 0;
		}
		case TCFLSH:
			switch (arg) {
			case TCOFLUSH:
				return 0;
			case TCIFLUSH:
			case TCIOFLUSH:
				{
					unsigned long flags;

					spin_lock_irqsave(&tty->lock, flags);
					ring_buffer_clear(&tty->read_buf);
					spin_unlock_irqrestore(&tty->lock, flags);
				}
				return 0;
			}
	}
	return -EINVAL;
}

int tty_ioctl(struct inode *i, struct file *f, unsigned int cmd, unsigned long arg)
{
	return tty_ioctl_tty(f->private_data, cmd, arg);
}

static void tty_release(struct inode *i, struct file *f)
{
	struct tty_struct *tty = (struct tty_struct *)f->private_data;
	unsigned long flags;
	if (!tty)
		return;

	spin_lock_irqsave(&tty->lock, flags);
	assert(tty->count > 0);
	if (!--tty->count)
		ring_buffer_clear(&tty->read_buf);
	spin_unlock_irqrestore(&tty->lock, flags);
}

int tty_poll(struct file *f, struct poll_context *ctx)
{
	struct tty_struct *tty = (struct tty_struct *)f->private_data;
	if (!tty) {
		poll_wait(f, NULL, ctx);
		return POLLNVAL;
	}

	poll_wait(f, &tty->wait_read, ctx);

	if (tty->count < 1)
		return POLLHUP;

	short mask = POLLOUT;
	{
		unsigned long flags;
		int readable;

		spin_lock_irqsave(&tty->lock, flags);
	if (tty->hung_up) {
		spin_unlock_irqrestore(&tty->lock, flags);
		return POLLIN | POLLHUP;
	}
		readable = get_n_read(tty) > 0;
		spin_unlock_irqrestore(&tty->lock, flags);
		if (readable)
			mask |= POLLIN;
	}
	return mask;
}

struct file_operations tty_fops = {
	.lseek = tty_lseek,
	.open = tty_open,
	.read = tty_read,
	.write = tty_write,
	.release = tty_release,
	.ioctl = tty_ioctl,
	.poll = tty_poll
};

extern void ps2_init(void);
extern void console_init(void);
extern void serial_init(void);

void tty_init(void)
{
	ps2_init();
	console_init();
	serial_init();
	register_chrdev(TTY_MAJOR, &tty_fops);
	pty_init();
}
