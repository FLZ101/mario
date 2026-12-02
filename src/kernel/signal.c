#include <signal.h>
#include <task.h>
#include <trap.h>
#include <sched.h>
#include <unistd.h>
#include <misc.h>

#include <mm/uaccess.h>

extern int sys_waitpid(int pid, int *status, int option);
extern void notify_parent(struct task_struct *p);

#define _S(nr) (1<<((nr)-1))

#define _BLOCKABLE (~(_S(SIGKILL) | _S(SIGSTOP)))

/* Legacy sigcontext uses 32 words before the x87 area.  Keep that layout and
 * append the full FXSAVE/XSAVE area at a 64-byte boundary so signal handlers
 * keep the musl-compatible fpstate while the kernel can restore XMM/YMM. */
#define SIG_FRAME_WORDS 32
#define SIG_FRAME_X87_OFFSET (SIG_FRAME_WORDS * sizeof(unsigned long))
#define SIG_FRAME_FPU_OFFSET \
	(((SIG_FRAME_X87_OFFSET + sizeof(struct x87_state)) + 63) & ~63UL)

typedef struct {
	void *ss_sp;
	int ss_flags;
	size_t ss_size;
} stack_t;

int sys_sigaltstack(const stack_t *ss, stack_t *old)
{
	stack_t zero = {0};
	(void)ss;

	if (old) {
		if (verify_area(VERIFY_WRITE, old, sizeof(zero)))
			return -EFAULT;
		memcpy_tofs(old, &zero, sizeof(zero));
	}

	return 0;
}

int sys_sigprocmask(int how, sigset_t *set, sigset_t *oset)
{
	sigset_t new_set = 0, old_set = current->blocked;
	unsigned long flags;
	int error;

	if (set) {
		error = verify_area(VERIFY_READ, set, sizeof(sigset_t));
		if (error)
			return error;
		new_set = get_fs_long((unsigned long *) set) & _BLOCKABLE;
	}
	if (oset) {
		error = verify_area(VERIFY_WRITE, oset, sizeof(sigset_t));
		if (error)
			return error;
	}

	spin_lock_irqsave(&current->lock, flags);
	old_set = current->blocked;
	if (set) {
		switch (how) {
		case SIG_BLOCK:
			current->blocked |= new_set;
			break;
		case SIG_UNBLOCK:
			current->blocked &= ~new_set;
			break;
		case SIG_SETMASK:
			current->blocked = new_set;
			break;
		default:
			spin_unlock_irqrestore(&current->lock, flags);
			return -EINVAL;
		}
	}
	spin_unlock_irqrestore(&current->lock, flags);

	if (oset)
		put_fs_long(old_set, (unsigned long *)oset);
	return 0;
}

int sys_sigpending(sigset_t *set)
{
	int error;
	unsigned long flags;
	sigset_t pending;

	error = verify_area(VERIFY_WRITE, set, sizeof(sigset_t));
	if (error)
		return error;

	spin_lock_irqsave(&current->lock, flags);
	pending = current->blocked & current->signal;
	spin_unlock_irqrestore(&current->lock, flags);

	put_fs_long(pending, (unsigned long *)set);
	return 0;
}

/*
 *  "Setting a signal action to SIG_IGN for a signal that is pending
 *   shall cause the pending signal to be discarded, whether or not
 *   it is blocked" (but SIGCHLD is unspecified)
 *
 *  "Setting a signal action to SIG_DFL for a signal that is pending
 *   and whose default action is to ignore the signal (for example,
 *   SIGCHLD), shall cause the pending signal to be discarded, whether
 *   or not it is blocked"
 *
 * Note the silly behaviour of SIGCHLD: SIG_IGN means that the signal
 * isn't actually ignored, but does automatic child reaping, while
 * SIG_DFL is explicitly said by POSIX to force the signal to be ignored.
 */
static void check_pending(int signum)
{
	struct sigaction *p;

	p = signum - 1 + current->sigaction;
	if (p->sa_handler == SIG_IGN) {
		if (signum == SIGCHLD)
			return;
		current->signal &= ~_S(signum);
		return;
	}
	if (p->sa_handler == SIG_DFL) {
		if (signum != SIGCONT && signum != SIGCHLD && signum != SIGWINCH)
			return;
		current->signal &= ~_S(signum);
		return;
	}
}

unsigned long sys_signal(int signum, void (*handler)(int))
{
	int err;
	struct sigaction tmp;
	unsigned long flags;
	unsigned long old_handler;

	if (signum < 1 || signum > 32)
		return -EINVAL;
	if (signum == SIGKILL || signum == SIGSTOP)
		return -EINVAL;
	if (handler != SIG_DFL && handler != SIG_IGN) {
		err = verify_area(VERIFY_READ, handler, 1);
		if (err)
			return err;
	}
	tmp.sa_handler = handler;
	tmp.sa_mask = 0;
	tmp.sa_flags = SA_ONESHOT | SA_NOMASK;
	tmp.sa_restorer = NULL;
	spin_lock_irqsave(&current->lock, flags);
	old_handler = (unsigned long)current->sigaction[signum-1].sa_handler;
	current->sigaction[signum-1] = tmp;
	check_pending(signum);
	spin_unlock_irqrestore(&current->lock, flags);
	return old_handler;
}

int sys_sigaction(int signum, const struct sigaction *act, struct sigaction *oldact)
{
	struct sigaction new_sa, *p;
	unsigned long flags;
	struct sigaction old_sa;

	if (signum < 1 || signum > 32)
		return -EINVAL;
	if (signum == SIGKILL || signum == SIGSTOP)
		return -EINVAL;
	p = signum - 1 + current->sigaction;
	if (act) {
		int err = verify_area(VERIFY_READ, act, sizeof(*act));
		if (err)
			return err;
		memcpy_fromfs(&new_sa, act, sizeof(struct sigaction));
		if (new_sa.sa_flags & SA_NOMASK)
			new_sa.sa_mask = 0;
		else {
			new_sa.sa_mask |= _S(signum);
			new_sa.sa_mask &= _BLOCKABLE;
		}
		if (new_sa.sa_handler != SIG_DFL && new_sa.sa_handler != SIG_IGN) {
			err = verify_area(VERIFY_READ, new_sa.sa_handler, 1);
			if (err)
				return err;
		}
		// Not supported
		if (new_sa.sa_flags & SA_SIGINFO)
			return -EINVAL;
	}
	if (oldact) {
		int err = verify_area(VERIFY_WRITE, oldact, sizeof(*oldact));
		if (err)
			return err;
	}
	spin_lock_irqsave(&current->lock, flags);
	if (oldact)
		old_sa = *p;
	if (act) {
		*p = new_sa;
		check_pending(signum);
	}
	spin_unlock_irqrestore(&current->lock, flags);

	if (oldact)
		memcpy_tofs(oldact, &old_sa, sizeof(old_sa));
	return 0;
}

/*
 * This sets tr->esp even though we don't actually use sigstacks yet..
 */
int do_sigreturn(struct trap_frame *tr)
{
#define COPY(x) tr->x = context.x

	struct sigcontext_struct context;
	struct x87_state saved;
	struct fpu_state fpu_saved;
	unsigned long flags;
	if (verify_area(VERIFY_READ, (void *)tr->esp, sizeof(context)))
		goto badframe;
	memcpy_fromfs(&context,(void *)tr->esp, sizeof(context));
	if (context.i387) {
		void *user_fpu = (void *)(context.i387 +
			(SIG_FRAME_FPU_OFFSET - SIG_FRAME_X87_OFFSET));

		if (verify_area(VERIFY_READ, (void *)context.i387, sizeof(saved)))
			goto badframe;
		memcpy_fromfs(&saved, (void *)context.i387, sizeof(saved));
		if (verify_area(VERIFY_READ, user_fpu, sizeof(fpu_saved)))
			goto badframe;
		memcpy_fromfs(&fpu_saved, user_fpu, sizeof(fpu_saved));
		fpu_restore(&fpu_saved);
		x87_restore(&saved);
	} else {
		fpu_reset();
	}
	spin_lock_irqsave(&current->lock, flags);
	current->blocked = context.old_mask & _BLOCKABLE;
	spin_unlock_irqrestore(&current->lock, flags);
	COPY(ds);
	COPY(es);
	COPY(fs);
	COPY(gs);
	COPY(ss);
	COPY(cs);
	COPY(eip);
	COPY(ecx);
	COPY(edx);
	COPY(ebx);
	COPY(esp);
	COPY(ebp);
	COPY(edi);
	COPY(esi);
	tr->eflags &= ~0x40DD5;
	tr->eflags |= context.eflags & 0x40DD5;
	tr->error_code = -1;		/* disable syscall checks */
	return context.eax;
badframe:
	do_exit(SIGSEGV);
	return 0;

#undef COPY
}

void setup_frame(struct sigaction *sa, unsigned long **fp, unsigned long eip,
		struct trap_frame *tr, int signr, unsigned long old_mask)
{
#define __CODE ((unsigned long)(frame+24))
#define CODE(x) ((unsigned long *) ((x)+__CODE))

	unsigned long *frame = *fp;
	struct x87_state saved = {0};
	struct fpu_state fpu_saved;
	const unsigned long frame_size = SIG_FRAME_FPU_OFFSET + sizeof(fpu_saved);

	frame -= ((frame_size + 63) & ~63UL) / sizeof(*frame);
	if (verify_area(VERIFY_WRITE, frame, frame_size))
		do_exit(SIGSEGV);
	void *user_x87 = (void *)((unsigned long)frame + SIG_FRAME_X87_OFFSET);
	void *user_fpu = (void *)((unsigned long)frame + SIG_FRAME_FPU_OFFSET);
	fpu_save(&fpu_saved);
	x87_save(&saved);
	x87_reset();
	memcpy_tofs(user_x87, &saved, sizeof(saved));
	memcpy_tofs(user_fpu, &fpu_saved, sizeof(fpu_saved));
	/* set up the "normal" stack seen by the signal handler (iBCS2) */
	put_fs_long(__CODE, frame);		// Return address
	put_fs_long(signr, frame+1);	// 1st argument
	put_fs_long(tr->gs, frame+2);
	put_fs_long(tr->fs, frame+3);
	put_fs_long(tr->es, frame+4);
	put_fs_long(tr->ds, frame+5);
	put_fs_long(tr->edi, frame+6);
	put_fs_long(tr->esi, frame+7);
	put_fs_long(tr->ebp, frame+8);
	put_fs_long((long)*fp, frame+9); // esp
	put_fs_long(tr->ebx, frame+10);
	put_fs_long(tr->edx, frame+11);
	put_fs_long(tr->ecx, frame+12);
	put_fs_long(tr->eax, frame+13);
	put_fs_long(current->thread.trap_no, frame+14);
	put_fs_long(current->thread.error_code, frame+15);
	put_fs_long(eip, frame+16);
	put_fs_long(tr->cs, frame+17);
	put_fs_long(tr->eflags, frame+18);
	put_fs_long(tr->esp, frame+19);
	put_fs_long(tr->ss, frame+20);
	put_fs_long((unsigned long)user_x87, frame+21);
	/* non-iBCS2 extensions.. */
	put_fs_long(old_mask, frame+22);
	put_fs_long(current->thread.cr2, frame+23);
	/* set up the return code... */
	put_fs_long(0x0000b858, CODE(0));		// popl %eax. Discard arguments of signal handler (currently there is only one)
	put_fs_long(SYS_sigreturn, CODE(2));	// movl $SYS_sigreturn, %eax
	put_fs_long(0x80cd0000, CODE(4));		// int $0x80
	*fp = frame;

#undef __CODE
#undef CODE
}

/*
 * Note that 'init' is a special process: it doesn't get signals it doesn't
 * want to handle. Thus you cannot kill init even with a SIGKILL even by
 * mistake.
 *
 * Note that we go through the signals twice: once to check the signals that
 * the kernel can handle, and then we build all the user-level signal handling
 * stack-frames in one go after that.
 */
int do_signal(struct trap_frame *tr, unsigned long old_mask)
{
	unsigned long m;
	unsigned long to_handle = 0;
	unsigned long *frame = NULL;
	unsigned long eip;
	unsigned long signr;
	struct sigaction *sa;
	unsigned long flags;

	/*
	 * Lock current around each pending-signal read-modify-write.  Blocking
	 * calls below (child reap, parent notification, schedule(), exit) must
	 * happen after dropping the lock because those paths take tasklist or
	 * scheduler locks.
	 */
	for (;;) {
		int stop_notify = 0;

		spin_lock_irqsave(&current->lock, flags);
		m = ~current->blocked;
		signr = current->signal & m;
		if (!signr) {
			spin_unlock_irqrestore(&current->lock, flags);
			break;
		}

		/* get & clear lowest signal no */
		__asm__ __volatile__ (
				"bsf %1, %1\n\t"
				"btrl %1, %0"
				:"+m"(current->signal), "+r"(signr)
				:);
		sa = current->sigaction + signr;
		signr++;

		if (sa->sa_handler == SIG_IGN) {
			spin_unlock_irqrestore(&current->lock, flags);
			if (signr != SIGCHLD)
				continue;
			/* check for SIGCHLD: it's special */
			while (sys_waitpid(-1, NULL, WNOHANG) > 0)
				/* nothing */;
			continue;
		}
		if (sa->sa_handler == SIG_DFL) {
			if (current->pid == 1) {
				spin_unlock_irqrestore(&current->lock, flags);
				continue;
			}
			switch (signr) {
			case SIGCONT: case SIGCHLD: case SIGWINCH:
				spin_unlock_irqrestore(&current->lock, flags);
				continue;

			case SIGSTOP: case SIGTSTP: case SIGTTIN: case SIGTTOU:
				current->state = TASK_STOPPED;
				current->exit_code = signr;
				if (!(current->p_pptr->sigaction[SIGCHLD-1].sa_flags &
						SA_NOCLDSTOP))
					stop_notify = 1;
				spin_unlock_irqrestore(&current->lock, flags);
				if (stop_notify)
					notify_parent(current);
				schedule();
				continue;

			case SIGQUIT: case SIGILL: case SIGTRAP:
			case SIGABRT: case SIGFPE: case SIGSEGV:
				/* no break */
			default: {
				int code = signr;

				current->signal |= _S(signr & 0x7f);
				if (signr == SIGKILL && current->group_exit_requested)
					code = current->group_exit_status;
				spin_unlock_irqrestore(&current->lock, flags);
				if (current->pid == current->tgid && (signr == SIGTERM || signr == SIGKILL))
					do_group_exit(code);
				else
					do_exit(code);
			}
			}
		}
		/*
		 * OK, we're invoking a handler
		 */
		if (tr->error_code >= 0) {	/* Is from system call? */
			if (tr->eax == -ERESTARTNOHAND ||
					(tr->eax == -ERESTARTSYS && !(sa->sa_flags & SA_RESTART)))
				tr->eax = -EINTR;
		}
		to_handle |= 1 << (signr-1);
		m &= ~sa->sa_mask;
		spin_unlock_irqrestore(&current->lock, flags);
	}

	if (tr->error_code >= 0) {
		if (tr->eax == -ERESTARTNOHAND ||
				tr->eax == -ERESTARTSYS ||
					tr->eax == -ERESTARTNOINTR) {
			tr->eax = tr->error_code;
			tr->eip -= 2; // restart the system call
		}
	}

	if (!to_handle)
		return 0;
	eip = tr->eip;
	frame = (unsigned long *)tr->esp;
	signr = 1;
	sa = current->sigaction;
	// set up the stack frames for signal handlers.
	// return from or restart the system call after all signal handlers are run
	for (m = 1; m; sa++, signr++, m += m) {
		if (m > to_handle)
			break;
		if (!(m & to_handle))
			continue;
		setup_frame(sa, &frame, eip, tr, signr, old_mask);
		eip = (unsigned long)sa->sa_handler;
		spin_lock_irqsave(&current->lock, flags);
		if (sa->sa_flags & SA_ONESHOT)
			sa->sa_handler = SIG_DFL;
		current->blocked |= sa->sa_mask;
		spin_unlock_irqrestore(&current->lock, flags);
		old_mask |= sa->sa_mask;

		/* force a supervisor-mode page-in of the signal handler to reduce races */
		__asm__("testb $0,%%fs:%0": :"m" (*(char *) eip));
		tr->cs = USER_CS; tr->ss = USER_DS;
		tr->ds = USER_DS; tr->es = USER_DS;
	}
	tr->esp = (unsigned long) frame;
	tr->eip = eip;		/* "return" to the first handler */
	current->thread.trap_no = current->thread.error_code = 0;
	return 1;
}

int do_sigsuspend(sigset_t *mask, struct trap_frame *tr)
{
	sigset_t old_mask;
	unsigned long flags;

	spin_lock_irqsave(&current->lock, flags);
	old_mask = current->blocked;
	current->blocked = *mask & _BLOCKABLE;
	spin_unlock_irqrestore(&current->lock, flags);
	tr->eax = -EINTR;
	while (1) {
		current->state = TASK_INTERRUPTIBLE;
		schedule();
		if (do_signal(tr, old_mask))
			return -EINTR;
	}
}
