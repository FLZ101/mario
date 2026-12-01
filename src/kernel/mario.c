#include <multiboot.h>
#include <trap.h>
#include <time.h>
#include <misc.h>
#include <irq.h>
#include <panic.h>
#include <sched.h>
#include <smp.h>
#include <futex.h>
#include <hda.h>
#include <x87.h>
#include <net/ethernet.h>
#include <net/worker.h>

#define __KERNEL_SYSCALLS__
#include <unistd.h>

#include <mm/e820.h>
#include <mm/ioremap.h>
#include <mm/mm.h>

#include <video/fb.h>
#include <video/fbcon.h>

#include <fs/fs.h>
#include <fs/proc.h>
#include <stack_protector.h>
#include <runtime_selftest.h>

#include <syscall_trace.h>

#define CMDLINE_MAX 256

static char saved_command_line[CMDLINE_MAX];
static char rdinit_path[CMDLINE_MAX];

const char *kernel_cmdline(void)
{
	return saved_command_line;
}

static void save_boot_cmdline(const struct multiboot_info *m)
{
	const char *cmdline;
	const char *option;
	size_t len;

	saved_command_line[0] = '\0';
	rdinit_path[0] = '\0';
	if (!(m->flags & MB_FLAG_CMDLINE) || !m->cmdline)
		return;

	cmdline = (const char *)__vir(m->cmdline);
	for (len = 0; len + 1 < sizeof(saved_command_line) && cmdline[len]; len++)
		saved_command_line[len] = cmdline[len];
	saved_command_line[len] = '\0';

	option = saved_command_line;
	while (*option) {
		while (*option == ' ')
			option++;
		if (!*option)
			break;
		if (!strncmp(option, "rdinit=", 7)) {
			const char *val = option + 7;
			size_t vlen = 0;

			while (val[vlen] && val[vlen] != ' ' &&
			       vlen + 1 < sizeof(rdinit_path)) {
				rdinit_path[vlen] = val[vlen];
				vlen++;
			}
			rdinit_path[vlen] = '\0';
		}
		while (*option && *option != ' ')
			option++;
	}
}

int kernel_thread(void (*fun)(void *), void *arg)
{
	int result;

	__asm__ __volatile__(
		"movl %%esp, %%esi\n\t"
		"movl %3, %%eax\n\t"
		"int $0x80\n\t"
		"cmpl %%esp, %%esi\n\t"
		"je 1f\n\t"
		"pushl %1\n\t"
		"call *%2\n\t"
		"jmp .\n\t"
		"1:"
		: "=a"(result)
		: "b"(arg), "c"(fun), "i"(SYS_fork)
		: "esi", "memory");
	return result;
}

#define MAX_INIT_ARGS 8
#define MAX_INIT_ENVS 8

static char *argv_init[MAX_INIT_ARGS+2] = { "init", NULL, };
static char *envp_init[MAX_INIT_ENVS+2] = { "HOME=/root", NULL, };

void init(void *arg)
{
	memcpy(current->comm, "[init]", sizeof("[init]"));

	// pid of init.exe is 1
	if (rdinit_path[0]) {
		execve(rdinit_path, argv_init, envp_init);
		hang("Fail to start rdinit (%s): %d", rdinit_path, errno);
	}
	execve("/sbin/initrd.exe", argv_init, envp_init);
	execve("/sbin/init.exe", argv_init, envp_init);
	hang("Fail to start init.exe: %d", errno);
}

static void cpu_idle(void)
{
	for (;;) {
		/*
		 * Keep interrupts disabled from the need_resched check until
		 * safe_halt() enables them and halts with sti; hlt. Otherwise
		 * a wakeup could arrive after the check but before the halt.
		 */
		cli();
		if (current->need_resched) {
			sti();
			schedule();
		} else {
			safe_halt();
		}
	}
}

void printk_init(struct multiboot_info *m);

__attribute__((no_stack_protector))
void mario(struct multiboot_info *m)
{
	__stack_chk_guard = 0x6d617269;
	percpu_init();
	/* Make fatal diagnostics available before normal serial tty setup. */
	panic_serial_init();
	printk_init(m);
	save_boot_cmdline(m);
	setup_memory_region(m);
	fb_early_init(m);
	hda_boot_options(m);
	paging_init(m);
	fb_map();
	page_alloc_init();
	runtime_selftest();
	trap_init();
	x87_init_cpu();
	fpu_init_cpu();
	irq_init();
	time_init();

	blkdev_init();
	buffer_init();
	chrdev_init();
	fs_init();

	/* Initialise runqueues before enabling interrupts or starting APs. */
	sched_init_smp();
	futex_init();

	sti();
	hda_init();
	ethernet_probe();
	ioremap_seal();
	/* The PIT is already running, which lets the AP start-up path wait on
	 * jiffies for INIT/SIPI pacing. */
	smp_init();
	/* rdtsc needs a running PIT for a known time base. */
	syscall_trace_calibrate();
	/* Start init first so it remains the oldest task and PID 1.  The fbcon
	 * worker is a kernel thread created only in framebuffer mode; if it is
	 * forked first it steals PID 1 from init.exe. */
	kernel_thread(init, NULL);
	fbcon_start();
	net_start();
	cpu_idle();
}
