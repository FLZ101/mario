#ifndef _PTY_H
#define _PTY_H

struct tty_struct;

void pty_init(void);
int pty_wait_write_space(struct tty_struct *tty);

#endif
