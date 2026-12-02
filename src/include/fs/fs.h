#ifndef _FS_H
#define _FS_H

#include <types.h>
#include <time.h>
#include <misc.h>
#include <errno.h>
#include <semaphore.h>
#include <limits.h>
#include <sched.h>

#include <mm/page_alloc.h>
#include <mm/uaccess.h>
#include <mm/mm.h>

#include <lib/spinlock.h>
#include <lib/stddef.h>
#include <lib/atomic.h>
#include <lib/bitops.h>
#include <lib/string.h>
#include <lib/list.h>

#include <fs/device.h>
#include <fs/blkdev.h>
#include <fs/buffer.h>
#include <fs/chrdev.h>
#include <fs/stat.h>
#include <fs/fcntl.h>
#include <fs/pipe.h>
#include <fs/poll.h>
#include <fs/mariofs/mariofs.h>
#include <fs/ext2/ext2.h>
#include <fs/fat/fat.h>

#define FS_NODEV		1
#define MS_RDONLY		1

struct file_system_type {
	struct super_block *(*read_super)(struct super_block *);
	struct list_head list;
	char *name;
	int fs_flags;
};

extern struct list_head file_systems;

int register_file_system(struct file_system_type *);
int unregister_file_system(struct file_system_type *);
struct file_system_type *get_fs_type(char *);

struct inode;
struct super_block;
struct super_operations {
	int (*read_inode)(struct inode *);
	int (*write_inode)(struct inode *);
	void (*delete_inode)(struct inode *);
	int (*write_super)(struct super_block *);
	void (*clear_inode)(struct inode *);
};

struct super_block {
	dev_t s_dev;
	unsigned long s_block_size;
	unsigned long s_state;
	unsigned long s_flags;
	struct super_operations *s_op;
	struct inode *s_covered; // the inode covering this filesystem tree
	struct inode *s_mounted; // the / inode of this filesystem tree
	struct semaphore s_sem;
	unsigned long s_magic;
	char *s_mountpoint;
	const char *s_fsname;
	union {
		struct mario_sb_info mario_sb;
		struct ext2_sb_info ext2_sb;
		struct fat_sb_info fat_sb;
	} u;
};

/* sb state bits */
#define SB_Dirty	0

#define sb_dirty(sb)	test_bit(SB_Dirty, &(sb)->s_state)

void sb_init(void);
void mount_root(void);
int get_mount_super(int index, struct super_block **sb);
int get_nr_mounts(void);

struct inode_operations {
	int (*lookup)(struct inode *, char *, int, struct inode **);
	int (*create)(struct inode *, char *, int, mode_t, struct inode **);
	int (*truncate)(struct inode *, int);
	int (*rmdir)(struct inode *, char *, int);
	int (*mkdir)(struct inode *, char *, int, int);
	int (*link)(struct inode *, struct inode *, char *, int);
	int (*unlink)(struct inode *, char *, int);
	int (*rename)(struct inode *, char *, int, struct inode *, char *, int);
	int (*mknod)(struct inode *,char *,int,int,int);
	int (*symlink) (struct inode *,char *,int,char *);
	int (*readlink) (struct inode *,char *,int);
	int (*follow_link)(struct inode *, struct inode *, int, mode_t, struct inode **);
};

#define MAX_LINK_COUNT 5

struct file_operations;

/*
 * To simplify things, when we access/modify the content of an inode,
 * we need to down i_sem
 */
struct inode {
	dev_t i_dev;
	unsigned long i_rdev;	/* Used in mariofs to store block number or
							   device number (for files under /dev/) */
	unsigned long i_ino;
	struct super_block *i_sb;
	off_t i_size;
	unsigned long i_block_size;
	unsigned long i_nr_block;
	struct inode_operations *i_op;
	struct file_operations *i_fop;
	struct inode *i_mount; // a weak reference to the covered inode
	struct list_head i_list;
	struct list_head i_hash;
	struct semaphore i_sem;
	unsigned long i_state;
	unsigned long i_count;
	umode_t i_mode;
	nlink_t i_nlink;	/* Currently I don't care about this field */
	int64_t i_atime, i_mtime, i_ctime;
	union {
		struct mario_inode_info mario_i;
		struct pipe_inode_info pipe_i;
		struct ext2_inode_info ext2_i;
		struct fat_inode_info fat_i;
	} u;
};

/* inode state bits */
#define I_Dirty		0
#define I_Up2date	1
#define I_Pipe		2
#define I_Hash		3
#define I_Socket	4
#define I_Deleting	5

#define inode_dirty(i)		test_bit(I_Dirty, &(i)->i_state)
#define inode_up2date(i)	test_bit(I_Up2date, &(i)->i_state)
#define inode_pipe(i)		test_bit(I_Pipe, &(i)->i_state)
#define inode_hashed(i)		test_bit(I_Hash, &(i)->i_state)
#define inode_socket(i)		test_bit(I_Socket, &(i)->i_state)
#define inode_deleting(i)	test_bit(I_Deleting, &(i)->i_state)

void inode_init(void);
void inode_invalidate(struct super_block *sb, ino_t ino);
int inode_is_busy(struct super_block *sb, ino_t ino);
struct inode *get_empty_inode(void);
struct inode *get_pipe_inode(void);
struct inode *get_socket_inode(void);
struct inode *iget(struct super_block *, int);
void iput(struct inode *);
void iref(struct inode *);

typedef int (*filldir_t)(void *, char *, int, off_t, ino_t, unsigned char);

struct file;
enum filemap_access_kind {
	FILEMAP_ACCESS_READ,
	FILEMAP_ACCESS_MMAP,
};

struct filemap_stats {
	unsigned long read_acquires;
	unsigned long mmap_acquires;
	unsigned long read_hits;
	unsigned long mmap_hits;
	unsigned long read_hits_mmap_filled;
	unsigned long mmap_hits_read_filled;
	unsigned long mmap_zero_hits;
	unsigned long misses;
	unsigned long loader_starts;
	unsigned long loader_errors;
	unsigned long waiters;
	unsigned long invalidations;
	unsigned long evictions;
	unsigned long budget_full;
	unsigned long uncached_bytes;
	unsigned long temporary_fallbacks;
	unsigned long cached_pages;
};

struct iovec;

struct file_operations {
	int (*open)(struct inode *, struct file *);
	void (*release)(struct inode *, struct file *);
	int (*lseek)(struct inode *, struct file *, off_t, int);
	int (*read)(struct inode *, struct file *, char *, int);
	/* Positional operations advance only the caller-provided position. */
	int (*read_at)(struct inode *, struct file *, char *, int, off64_t *);
	int (*read_page)(struct inode *, off64_t, char *, unsigned long);
	int (*write)(struct inode *, struct file *, char *, int);
	/* Unlike write(), write_at() must not apply O_APPEND or change f_pos. */
	int (*write_at)(struct inode *, struct file *, char *, int, off64_t *);
	int (*readdir)(struct inode *, struct file *, void *, filldir_t);
	int (*mmap)(struct inode *, struct file *, struct vm_area_struct *);
	int (*ioctl)(struct inode *, struct file *, unsigned int, unsigned long);
	int (*poll)(struct file *, struct poll_context *);
	int (*readv)(struct file *, const struct iovec *, unsigned int);
	int (*writev)(struct file *, const struct iovec *, unsigned int);
	int share_on_fork;
};

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

struct file {
	off64_t f_pos;
	mode_t f_mode;
	unsigned short f_flags;
	unsigned short f_count;
	struct inode *f_inode;
	struct file_operations *f_op;
	void *private_data;
};

extern struct file_operations fifo_fops;

void file_init(void);
struct file *get_empty_file(void);
struct file *get_fd_file(unsigned int fd, const struct file_operations *ops);
void file_set_nonblock(struct file *file, int enabled);
int install_fd_file(struct file *file, int close_on_exec);
int dup_fd_file(unsigned int old_fd, unsigned int target, int exact, int close_on_exec);
int get_two_empty_files(struct file *res[2]);
void put_file(struct file *);
void release_file(struct file *, int release);
void fref(struct file *);

struct fs_struct {
	int count;
	mode_t umask;
	struct inode *root, *pwd;
};

static inline mode_t fs_mask_mode(mode_t mode)
{
	return mode & ~__atomic_load_n(&current->fs->umask, __ATOMIC_RELAXED);
}

struct files_struct {
	int count;
	fd_set close_on_exec;
	struct file *fd[NR_OPEN];
};

void fs_init(void);

int getname(const char *, char **);
void putname(char *);

int namei_at(int dirfd, const char *pathname, struct inode **res_inode, int follow);
int namei(const char *, struct inode **, int follow);
int _namei(char *pathname, struct inode *base, struct inode **res_inode, int follow);
int dir_namei(char *pathname, int *namelen, char **name,
	struct inode *base, struct inode **res_inode);
int open_namei(char *, int, mode_t, struct inode **, struct inode *);
int do_openat(int dirfd, char *filename, int flags, mode_t mode);

int generic_file_mmap(struct inode *, struct file *, struct vm_area_struct *);
int generic_file_read(struct inode *, struct file *, char *, int);
int generic_file_read_at(struct inode *, struct file *, char *, int,
			 off64_t *);
int filemap_get_page(struct file *, off64_t, enum filemap_access_kind,
		     unsigned long *);
void filemap_update_cached_range(struct inode *, off64_t, const char *,
				 unsigned long);
void filemap_invalidate_pages(struct inode *, unsigned long);
void filemap_invalidate_inode(struct inode *);
void filemap_get_stats(struct filemap_stats *);
void filemap_reset_stats(void);

#endif /* _FS_H */
