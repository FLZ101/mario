#include <pthread.h>
#include <dirent.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

/*
 * Exercise the clone/futex pthread path with a small contended counter.  The
 * shell test runs this with eight CPUs so clone children spread across the
 * per-CPU runqueues.
 */
#define THREADS 8
#define ITERATIONS 20000

static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;
static int counter;
static pid_t worker_tids[THREADS];
static volatile int workers_ready;
static volatile int workers_release;

static void *worker(void *arg)
{
	long id = (long)arg;
	int i;

	worker_tids[id] = syscall(SYS_gettid);
	__sync_fetch_and_add(&workers_ready, 1);
	while (__sync_val_compare_and_swap(&workers_release, 0, 0) == 0)
		sched_yield();
	for (i = 0; i < ITERATIONS; i++) {
		pthread_mutex_lock(&counter_lock);
		counter++;
		pthread_mutex_unlock(&counter_lock);
	}
	return (void *)(id + 1);
}

static int proc_hides_worker_threads(pid_t main_pid)
{
	DIR *proc = opendir("/proc");
	struct dirent *entry;
	int hidden = proc != NULL;

	if (proc == NULL)
		return 0;
	while ((entry = readdir(proc)) != NULL) {
		char *end;
		long pid = strtol(entry->d_name, &end, 10);

		if (end == entry->d_name || *end != '\0')
			continue;
		for (int index = 0; index < THREADS; index++) {
			if (pid == worker_tids[index] && pid != main_pid)
				hidden = 0;
		}
	}
	closedir(proc);
	return hidden;
}

static int proc_lists_worker_threads(pid_t main_pid)
{
	char path[64];
	DIR *tasks;
	struct dirent *entry;
	int found[THREADS] = {0};
	int visible = 1;

	snprintf(path, sizeof(path), "/proc/%d/task", main_pid);
	tasks = opendir(path);
	if (tasks == NULL)
		return 0;
	while ((entry = readdir(tasks)) != NULL) {
		char *end;
		long tid = strtol(entry->d_name, &end, 10);

		if (end == entry->d_name || *end != '\0')
			continue;
		for (int index = 0; index < THREADS; index++) {
			if (tid == worker_tids[index])
				found[index] = 1;
		}
	}
	closedir(tasks);
	for (int index = 0; index < THREADS; index++)
		if (!found[index])
			visible = 0;
	return visible;
}

int main(void)
{
	pthread_t threads[THREADS];
	void *ret;
	pid_t main_tid = syscall(SYS_gettid);
	int i;

	printf("main pid=%d tid=%d\n", getpid(), main_tid);
	for (i = 0; i < THREADS; i++) {
		int rc = pthread_create(&threads[i], NULL, worker, (void *)(long)i);
		if (rc) {
			printf("pthread_create %d failed: %d\n", i, rc);
			return 1;
		}
	}
	while (__sync_val_compare_and_swap(&workers_ready, 0, 0) != THREADS)
		sched_yield();
	if (!proc_hides_worker_threads(getpid())) {
		puts("proc-thread-entries-visible");
		__sync_lock_test_and_set(&workers_release, 1);
		return 1;
	}
	if (!proc_lists_worker_threads(getpid())) {
		puts("proc-task-entries-hidden");
		__sync_lock_test_and_set(&workers_release, 1);
		return 1;
	}
	puts("proc-thread-entries-hidden");
	puts("proc-task-entries-visible");
	__sync_lock_test_and_set(&workers_release, 1);

	for (i = 0; i < THREADS; i++) {
		int rc = pthread_join(threads[i], &ret);
		if (rc || ret != (void *)(long)(i + 1)) {
			printf("pthread_join %d failed rc=%d ret=%p\n", i, rc, ret);
			return 1;
		}
	}

	printf("counter=%d\n", counter);
	if (counter != THREADS * ITERATIONS)
		return 1;

	for (i = 0; i < THREADS; i++) {
		int j;
		if (worker_tids[i] == main_tid)
			return 1;
		for (j = i + 1; j < THREADS; j++)
			if (worker_tids[i] == worker_tids[j])
				return 1;
	}
	puts("pthread-ok");
	return 0;
}
