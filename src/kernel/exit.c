#include <sched.h>
#include <signal.h>
#include <fs/tty/tty.h>
#include <misc.h>
#include <futex.h>

#include <syscall_trace.h>

#include <errno.h>

#include <mm/uaccess.h>
#include <mm/mm.h>

extern void free_page_tables(struct task_struct *);
extern void exit_mmap(struct task_struct *);
extern void exit_files(void);
extern void exit_fs(void);

int send_sig(unsigned long sig, struct task_struct *p, int priv)
{
	unsigned long flags;
	int ret = 0;

	if (!p || sig > 32)
		return -EINVAL;
	if (!sig)
		return 0;

	/*
	 * p->lock serialises signal-pending/action and stop-state updates with
	 * do_signal() and the scheduling wake-up scan.  Callers normally already
	 * hold tasklist_lock, but trap and timer code can call this directly, so
	 * the task lock is IRQ-safe.
	 */
	spin_lock_irqsave(&p->lock, flags);
	if (p->state == TASK_ZOMBIE)
		goto out;
	if ((sig == SIGKILL) || (sig == SIGCONT)) {
		if (p->state == TASK_STOPPED) {
			p->state = TASK_RUNNING;
			if (p->counter < MAX_COUNTER)
				p->counter = MAX_COUNTER;
		}
		p->exit_code = 0;
		p->signal &= ~( (1<<(SIGSTOP-1)) | (1<<(SIGTSTP-1)) |
				(1<<(SIGTTIN-1)) | (1<<(SIGTTOU-1)) );
	}
	/* Depends on order SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU */
	if ((sig >= SIGSTOP) && (sig <= SIGTTOU))
		p->signal &= ~(1<<(SIGCONT-1));

	unsigned long mask = 1 << (sig-1);
	struct sigaction *sa = p->sigaction + (sig-1);

	/* don't bother with ignored signals (but SIGCHLD is special) */
	if (sa->sa_handler == SIG_IGN && sig != SIGCHLD)
		goto out;
	/* some signals are ignored by default.. (but SIGCONT already did its deed) */
	if ((sa->sa_handler == SIG_DFL) &&
	    (sig == SIGCONT || sig == SIGCHLD || sig == SIGWINCH))
		goto out;
	p->signal |= mask;
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return ret;
}

/*
 * kill_pg() sends a signal to a process group: this is what the tty
 * control characters do (^C, ^Z etc)
 */
static int __kill_pg(int pgrp, int sig, int priv)
{
	struct task_struct *p;
	int err, res = -ESRCH;
	int cnt = 0;

	if (sig < 0 || sig > 32 || pgrp <= 0)
		return -EINVAL;
	for_each_task(p) {
		if (p->pgrp == pgrp) {
			if ((err = send_sig(sig, p, priv)) != 0)
				res = err;
			else {
				wake_up_signalled_process(p);
				cnt++;
			}
		}
	}
	return cnt ? 0 : res;
}

int kill_pg(int pgrp, int sig, int priv)
{
	unsigned long flags;
	int res;

	spin_lock_irqsave(&tasklist_lock, flags);
	res = __kill_pg(pgrp, sig, priv);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return res;
}

/*
 * kill_sl() sends a signal to the session leader: this is used
 * to send SIGHUP to the controlling process of a terminal when
 * the connection is lost.
 */
int kill_sl(int session, int sig, int priv)
{
	struct task_struct *p;
	unsigned long flags;
	int err, res = -ESRCH;
	int cnt = 0;

	if (sig < 0 || sig > 32 || session <= 0)
		return -EINVAL;
	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(p) {
		if (p->session == session && p->leader) {
			if ((err = send_sig(sig, p, priv)) != 0)
				res = err;
			else {
				wake_up_signalled_process(p);
				cnt++;
			}
		}
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return cnt ? 0 : res;
}

int kill_proc(int pid, int sig, int priv)
{
	struct task_struct *p;
	unsigned long flags;
	int ret = -ESRCH;

	if (sig < 0 || sig > 32)
		return -EINVAL;
	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(p) {
		if (p->pid == pid) {
			ret = send_sig(sig, p, priv);
			if (!ret)
				wake_up_signalled_process(p);
			break;
		}
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return ret;
}

int sys_tkill(pid_t tid, int sig)
{
	if (tid <= 0)
		return -EINVAL;
	return kill_proc(tid, sig, 0);
}

int sys_kill(int pid, int sig)
{
	int err, res = 0, cnt = 0;

	if (!pid)
		return kill_pg(current->pgrp, sig, 0);
	if (pid == -1) {
		struct task_struct *p;
		unsigned long flags;

		spin_lock_irqsave(&tasklist_lock, flags);
		for_each_task(p) {
			if (p->pid > 1 && p != current) {
				cnt++;
				if ((err = send_sig(sig, p, 0)) != -EPERM)
					res = err;
				if (!err)
					wake_up_signalled_process(p);
			}
		}
		spin_unlock_irqrestore(&tasklist_lock, flags);
		return cnt ? res : -ESRCH;
	}
	if (pid < 0)
		return kill_pg(-pid, sig, 0);
	return kill_proc(pid, sig, 0);
}

int signal_process(int pid, unsigned long start_ticks, int sig)
{
	struct task_struct *task;
	unsigned long flags;
	int ret = -ESRCH;

	if (pid <= 0)
		return -EINVAL;
	if (pid == 1 || pid == current->tgid)
		return -EPERM;

	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(task) {
		if (task->pid != pid)
			continue;
		if (task->tgid == pid && task->start_ticks == start_ticks && task->state != TASK_ZOMBIE) {
			ret = send_sig(sig, task, 0);
			wake_up_signalled_process(task);
		}
		break;
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return ret;
}

/*
 * Orphaned process groups are not to be affected by terminal-generated stop signals.
 * Newly orphaned process groups are to receive a SIGHUP and a SIGCONT.
 */
static int __is_orphaned_pgrp(int pgrp)
{
	struct task_struct *p;
	int ret = 1;

	for_each_task(p) {
		if ((p->pgrp != pgrp) ||
				(p->state == TASK_ZOMBIE) ||
					(p->p_pptr->pid == 1))
			continue;
		if ((p->p_pptr->pgrp != pgrp) &&
				(p->p_pptr->session == p->session)) {
			ret = 0;
			break;
		}
	}
	return ret;
}

int is_orphaned_pgrp(int pgrp)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&tasklist_lock, flags);
	ret = __is_orphaned_pgrp(pgrp);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return ret;
}

static int __has_stopped_jobs(int pgrp)
{
	struct task_struct * p;
	int ret = 0;

	for_each_task(p) {
		if (p->pgrp != pgrp)
			continue;
		if (p->state == TASK_STOPPED) {
			ret = 1;
			break;
		}
	}
	return ret;
}

static int has_stopped_jobs(int pgrp)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&tasklist_lock, flags);
	ret = __has_stopped_jobs(pgrp);
	spin_unlock_irqrestore(&tasklist_lock, flags);
	return ret;
}

void notify_parent(struct task_struct *p)
{
	if (p->p_pptr == init_task.next_task)
		p->exit_signal = SIGCHLD;
	send_sig(p->exit_signal, p->p_pptr, 1);
	wake_up_all(&p->p_pptr->wait_chldexit); // The parent may be blocking due to vfork
}

void do_exit(long code)
{
	struct task_struct *p;
	unsigned long flags;

	/*
	 * init_task doesn't exit
	 */
	if (current == &init_task)
		return;

	if (current == init_task.next_task) {
		hang("init exits with %d", code);
	}

	/*
	 * Cancel any pending ITIMER_REAL before task exit so an uncancelled
	 * alarm cannot remain linked in timer_head after free_task_struct()
	 * releases or poisons the task page.
	 */
	current->it_real_incr = 0;
	del_timer(&current->real_timer);

	/*
	 * Publish thread death before releasing the address space.  For a
	 * process leader this address may live in the process mm that
	 * free_page_tables() is about to unmap, so writing it after page-table
	 * teardown would fault on a no-longer-mapped user page.  For a non-leader
	 * thread this is also the futex that wakes pthread_join(); the group
	 * leader waits for those threads to reach TASK_ZOMBIE below before
	 * tearing down the shared mm.
	 */
	if (current->clear_child_tid) {
		/*
		 * clear_child_tid is a user pointer.  In a CLONE_VM process every
		 * thread shares the same mm, so another thread can unmap the VMA
		 * that contains it.  musl's detached-thread path can even unmap the
		 * thread stack, plus any per-thread tid word placed on it, before
		 * issuing the final exit syscall.  put_fs_long() is not fault-safe,
		 * so verify_area() first to keep an unmapped pointer from faulting
		 * here and recursively calling do_exit() from do_page_fault().
		 */
		if (!verify_area(VERIFY_WRITE, current->clear_child_tid,
				 sizeof(unsigned long)))
			put_fs_long(0, current->clear_child_tid);
		/* Wake even if the store was skipped: waiters match by address. */
		futex_wake(current->clear_child_tid, 1);
		current->clear_child_tid = NULL;
	}

	if (current->leader && current->tty)
		tty_detach_session(current->tty, current->session);

	/*
	 * CLONE_VM/FILES/FS tasks share these structures with their group
	 * leader.  A non-leader thread exit must only drop its reference; the
	 * final process exit is responsible for releasing the underlying pages,
	 * descriptors, and filesystem state.
	 */
	if (current->clone_flags & CLONE_VM) {
		atomic_dec(&current->mm->mm_users);
	} else {
		exit_mmap(current);
		free_page_tables(current);
	}
	if (!(current->clone_flags & CLONE_FILES))
		exit_files();
	if (!(current->clone_flags & CLONE_FS))
		exit_fs();

	/*
	 * Check to see if any process groups have become orphaned
	 * as a result of our exiting, and if they have any stopped
	 * jobs, send them a SIGUP and then a SIGCONT.
	 *
	 * Case i: Our father is in a different pgrp than we are
	 * and we were the only connection outside, so our pgrp
	 * is about to become orphaned.
 	 */
	if ((current->p_pptr->pgrp != current->pgrp) &&
			(current->p_pptr->session == current->session) &&
				is_orphaned_pgrp(current->pgrp) &&
					has_stopped_jobs(current->pgrp)) {
		kill_pg(current->pgrp, SIGHUP, 1);
		kill_pg(current->pgrp, SIGCONT, 1);
	}

	/*
	 * Make init inherit all the child processes
	 */
	/*
	 * The child/sibling links are shared with init (the new parent) and,
	 * for CLONE_THREAD parents, several group members can exit on
	 * different CPUs at the same time.  Hold tasklist_lock while moving
	 * children to init and use the locked traversal/signal helpers below
	 * so those calls do not try to take tasklist_lock again.
	 */
	spin_lock_irqsave(&tasklist_lock, flags);
	while ((p = current->p_cptr) != NULL) {
		current->p_cptr = p->p_osptr;
		p->p_ysptr = NULL;
		p->p_pptr = init_task.next_task;	/* init process */
		p->p_osptr = p->p_pptr->p_cptr;
		if (p->p_osptr)
			p->p_osptr->p_ysptr = p;
		p->p_pptr->p_cptr = p;
		if (p->state == TASK_ZOMBIE)
			notify_parent(p);

		if ((p->pgrp != current->pgrp) &&
				(p->session == current->session) &&
					__is_orphaned_pgrp(p->pgrp) &&
						__has_stopped_jobs(p->pgrp)) {
			__kill_pg(p->pgrp, SIGHUP, 1);
			__kill_pg(p->pgrp, SIGCONT, 1);
		}
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	/* Preserve trace CPU counters before the task can be reaped/freed. */
	syscall_trace_task_exit(current);
	spin_lock_irqsave(&current->lock, flags);
	current->exit_code = code;
	current->state = TASK_ZOMBIE;
	spin_unlock_irqrestore(&current->lock, flags);
	schedule();
}

int sys_exit(int error_code)
{
	do_exit((error_code&0xff)<<8);
	return 0;
}

/*
 * exit_group(2) terminates every task in the current thread group.  Live
 * workers are signalled and woken, then we wait until each has committed to
 * exit so the leader does not tear down the shared mm while another thread
 * is still running.  Zombie workers are left for do_exit()'s existing
 * reparent-to-init logic so they are reaped only after their final context
 * switch has safely parked them.
 */
void do_group_exit(long code)
{
	unsigned long flags;

	spin_lock_irqsave(&current->lock, flags);
	current->blocked = ~0UL;
	spin_unlock_irqrestore(&current->lock, flags);

	/*
	 * Threads that have published their userspace death (pthread_join
	 * returns) may still be running the tail of do_exit() on another CPU.
	 * Tearing down the shared mm while one of those tasks is still between
	 * "clear child tid" and the final schedule() would free user pages that
	 * the thread may still fault on.  Wait until every other thread in this
	 * group has committed to exit and has been parked by its final context
	 * switch.  We do not reap them here: the leader's do_exit() reparents
	 * those zombies to init, which can then safely reap the parked tasks.
	 */
	for (;;) {
		struct task_struct *task;
		int done = 1;

		spin_lock_irqsave(&tasklist_lock, flags);
		for_each_task(task) {
			if (task == current || task->tgid != current->tgid)
				continue;
			if (task->state != TASK_ZOMBIE) {
				send_sig(SIGKILL, task, 1);
				wake_up_signalled_process(task);
				done = 0;
			} else if (!task->parked) {
				done = 0;
			}
		}
		spin_unlock_irqrestore(&tasklist_lock, flags);
		if (done)
			break;
		schedule_timeout(1);
	}

	do_exit(code);
}

int sys_exit_group(int error_code)
{
	long code = (error_code & 0xff) << 8;
	struct task_struct *leader;
	unsigned long flags;

	if (current->pid == current->tgid) {
		do_group_exit(code);
		return 0;
	}

	spin_lock_irqsave(&tasklist_lock, flags);
	for_each_task(leader) {
		if (leader->pid != current->tgid)
			continue;
		spin_lock(&leader->lock);
		if (!leader->group_exit_requested) {
			leader->group_exit_status = code;
			leader->group_exit_requested = 1;
		}
		spin_unlock(&leader->lock);
		send_sig(SIGKILL, leader, 1);
		wake_up_signalled_process(leader);
		break;
	}
	spin_unlock_irqrestore(&tasklist_lock, flags);
	do_exit(code);
	return 0;
}

int sys_waitpid(int pid, int *stat_addr, int option)
{
	int res, flag;
	/* Defer user writes until tasklist_lock is released. */
	int status = 0;
	int write_status = 0;
	struct task_struct *p;
	struct task_struct *reaped = NULL;
	unsigned long flags;
	wait_queue_node_t node;
	init_wait_queue_node(&node, current);

	if (stat_addr) {
		res = verify_area(VERIFY_WRITE, stat_addr, sizeof(int));
		if (res)
			return res;
	}
	in_wait_queue(&current->wait_chldexit, &node);
repeat:
	flag = 0;
	spin_lock_irqsave(&tasklist_lock, flags);
 	for (p = current->p_cptr; p; p = p->p_osptr) {
 		if (pid > 0) {
 			if (p->pid != pid)
 				continue;
 		} else if (!pid) {
 			if (p->pgrp != current->pgrp)
 				continue;
 		} else if (pid != -1) {
 			if (p->pgrp != -pid)
 				continue;
 		}

 		flag = 1;
 		if (p->state == TASK_STOPPED) {
			if (!p->exit_code || !(option & WUNTRACED))
 				continue;
			if (stat_addr) {
				status = (p->exit_code << 8) | 0x7f;
				write_status = 1;
			}
 			p->exit_code = 0;
 			res = p->pid;
			goto unlock;
		} else if (p->state == TASK_ZOMBIE && p->parked) {
			current->stime_children += p->stime + p->stime_children;
			current->utime_children += p->utime + p->utime_children;

			if (stat_addr) {
				status = p->exit_code;
				write_status = 1;
			}
 			res = p->pid;
			remove_task_links_locked(p);
			reaped = p;
			goto unlock;
 		}
	}
	if (flag) {
		res = 0;
		if (option & WNOHANG)
			goto unlock;
		current->state = TASK_INTERRUPTIBLE;
		spin_unlock_irqrestore(&tasklist_lock, flags);
		schedule();
		current->signal &= ~(1<<(SIGCHLD-1));
		res = -ERESTARTSYS;
		if (current->signal & ~current->blocked)
			goto tail;
		goto repeat;
	}
	res = -ECHILD;
unlock:
	spin_unlock_irqrestore(&tasklist_lock, flags);
	/* Write the child status after dropping the IRQ-disabled tasklist lock. */
	if (write_status)
		put_fs_long(status, stat_addr);
	if (reaped != NULL)
		free_task_struct(reaped);
tail:
	out_wait_queue(&current->wait_chldexit, &node);
	return res;
}

int sys_wait4(int pid, int *stat_addr, int option/*, struct rusage *rusage */)
{
	return sys_waitpid(pid, stat_addr, option);
}
