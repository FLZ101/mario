#include <fs/fs.h>

#include <misc.h>

#include <mm/kmalloc.h>

#include <lib/string.h>

extern int lookup(struct inode *dir, char *name, int len, struct inode **res);

/* Initialized in @blkdev_init() */
dev_t ROOT_DEV = 0;

#define NR_SUPER	32

static struct super_block all[NR_SUPER];

/* To simplify things, only one process can do mount/umount at a time */
static struct semaphore sb_sem;

void sb_init(void)
{
	int i;

	for (i = 0; i < NR_SUPER; i++) {
		all[i].s_dev = 0;
		all[i].s_flags = 0;
		all[i].s_mountpoint = NULL;
		all[i].s_fsname = NULL;
		init_MUTEX(&all[i].s_sem);
	}

	init_MUTEX(&sb_sem);
}

static struct super_block *get_super(dev_t dev)
{
	int i;

	if (!dev)
		return NULL;
	for (i = 0; i < NR_SUPER; i++)
		if (all[i].s_dev == dev)
			return all + i;
	return NULL;
}

static struct super_block *get_super_by_type(struct file_system_type *fs)
{
	int i;

	for (i = 0; i < NR_SUPER; i++)
		if (all[i].s_fsname == fs->name)
			return all + i;
	return NULL;
}

static int write_super(struct super_block *sb)
{
	if (!sb_dirty(sb))
		return 0;

	clear_bit(SB_Dirty, &(sb)->s_state);
	if (sb->s_op && sb->s_op->write_super)
		return sb->s_op->write_super(sb);

	return 0;
}

static struct super_block *read_super(dev_t dev, char *name,
				      unsigned long flags)
{
	struct super_block *sb;
	struct file_system_type *fs;

	if (dev && (sb = get_super(dev)))
		return sb;

	if (!(fs = get_fs_type(name)))
		return NULL;
	if (!dev && (sb = get_super_by_type(fs)))
		return sb;

	for (sb = all; ; sb++) {
		if (sb >= all + NR_SUPER)
			return NULL;
		if (!sb->s_dev && !sb->s_fsname)
			break;
	}
	sb->s_dev = dev;
	sb->s_flags = flags;
	if (!fs->read_super(sb)) {
		sb->s_dev = 0;
		return NULL;
	}
	sb->s_fsname = fs->name;
	return sb;
}

void mount_root(void)
{
	struct inode *i;
	struct super_block *sb = NULL;
	struct list_head *pos;
	struct file_system_type *tmp;

	down(&sb_sem);
	list_for_each(pos, &file_systems) {
		tmp = list_entry(pos, struct file_system_type, list);
		if (tmp->fs_flags & FS_NODEV)
			continue;
		sb = read_super(ROOT_DEV, tmp->name, 0);
		if (sb) {
			/* NOTE! this inode would be referenced 4 times */
			i = sb->s_mounted;
			iref(i);
			iref(i);
			sb->s_covered = NULL;
			if (!sb->s_mountpoint) {
				sb->s_mountpoint = kmalloc(2);
				if (!sb->s_mountpoint)
					hang("mount_root mountpoint");
				sb->s_mountpoint[0] = '/';
				sb->s_mountpoint[1] = '\0';
			}
			current->fs->pwd = i;
			current->fs->root = i;
			break;
		}
	}
	up(&sb_sem);

	if (!sb)
		hang("mount_root fails");
}

extern int fs_may_mount(dev_t dev);
extern int fs_may_umount(struct super_block *sb, struct inode *mount_root);
extern void invalidate_inodes(struct super_block *sb);

static int do_mount(dev_t dev, char *dir_name,
		    struct file_system_type *fs_type, char *mountpoint,
		    unsigned long flags)
{
	struct inode *dir_i;
	struct super_block *sb;
	int error;

	error = namei(dir_name, &dir_i, 0);
	if (error)
		goto fail;
	if (!S_ISDIR(dir_i->i_mode)) {
		iput(dir_i);
		error = -ENOTDIR;
		goto fail;
	}

	// Does not allow overlay
	if (dir_i->i_count != 1 || dir_i->i_mount) {
		iput(dir_i);
		error = -EBUSY;
		goto fail;
	}

	if (dev && !fs_may_mount(dev)) {
		iput(dir_i);
		error = -EBUSY;
		goto fail;
	}
	sb = read_super(dev, fs_type->name, flags);
	if (!sb) {
		iput(dir_i);
		error = -EINVAL;
		goto fail;
	}

	// Already mounted
	if (sb->s_covered) {
		iput(dir_i);
		error = -EBUSY;
		goto fail;
	}

	sb->s_mountpoint = kmalloc(strlen(mountpoint) + 1);
	if (!sb->s_mountpoint) {
		iput(dir_i);
		error = -ENOMEM;
		goto fail;
	}
	memcpy(sb->s_mountpoint, mountpoint, strlen(mountpoint) + 1);
	sb->s_covered = dir_i;
	dir_i->i_mount = sb->s_mounted;
	pr_info("mount dev=%x dir=%s type=%s\n", dev, mountpoint,
		fs_type->name);
	return 0;

fail:
	pr_err("mount failed dev=%x dir=%s err=%d\n", dev, mountpoint, error);
	return error;
}

int sys_mount(char *dev_name, char *dir_name, char *type,
	unsigned long mountflags, void *data)
{
	int error;
	char *tmp;
	char *dir_copy;
	dev_t dev;
	struct inode *inode;
	struct file_system_type *fs_type;

	if (getname(type, &tmp))
		return -ENODEV;
	fs_type = get_fs_type(tmp);
	putname(tmp);
	if (!fs_type)
		return -ENODEV;
	error = getname(dir_name, &dir_copy);
	if (error)
		return error;
	dev = 0;
	if (!(fs_type->fs_flags & FS_NODEV)) {
		error = namei(dev_name, &inode, 0);
		if (error)
			goto out;
		if (!S_ISBLK(inode->i_mode)) {
			iput(inode);
			error = -ENOTBLK;
			goto out;
		}
		dev = inode->i_rdev;
		iput(inode);
		if (MAJOR(dev) >= MAX_BLKDEV) {
			error = -ENXIO;
			goto out;
		}
	}
	/*
	 * sb_sem makes mount/umount table mutation mutually exclusive.  It must
	 * not be taken in get_mount_super(): a mount of debugfs may call
	 * sysfs_lookup(), which itself walks the mount table, so acquiring the
	 * semaphore recursively would deadlock.
	 */
	down(&sb_sem);
	error = do_mount(dev, dir_name, fs_type, dir_copy, mountflags);
	up(&sb_sem);
out:
	putname(dir_copy);
	return error;
}

static int do_umount_sb(struct super_block *sb)
{
	int ret;

	if (!sb || !sb->s_covered)
		return -EINVAL;
	if (!fs_may_umount(sb, sb->s_mounted))
		return -EBUSY;
	sb->s_covered->i_mount = NULL;
	iput(sb->s_covered);
	sb->s_covered = NULL;
	iput(sb->s_mounted);
	sb->s_mounted = NULL;
	invalidate_inodes(sb);
	if (sb->s_mountpoint) {
		kfree(sb->s_mountpoint);
		sb->s_mountpoint = NULL;
	}
	sb->s_fsname = NULL;
	ret = write_super(sb);
	sb->s_dev = 0; // !!!
	return ret;
}

/*
 * Is it right?
 */
int sys_umount(char *name)
{
	struct inode *inode;
	struct super_block *sb;
	char *name_copy;
	int error;

	error = getname(name, &name_copy);
	if (error)
		return error;

	down(&sb_sem);
	error = namei(name, &inode, 0);
	if (error)
		goto out_sem;
	if (S_ISBLK(inode->i_mode)) {
		dev_t dev = inode->i_rdev;

		iput(inode);
		if (MAJOR(dev) >= MAX_BLKDEV) {
			error = -ENXIO;
			goto out_sem;
		}
		if (dev == ROOT_DEV) {
			error = -EBUSY;
			goto out_sem;
		}
		sb = get_super(dev);
		if (!sb || !sb->s_covered) {
			error = -EINVAL;
			goto out_sem;
		}
	} else if (S_ISDIR(inode->i_mode)) {
		// If inode->i_sb is not mounted or inode is not the root
		if (!inode->i_sb->s_covered || inode->i_sb->s_mounted != inode) {
			iput(inode);
			error = -EINVAL;
			goto out_sem;
		}
		sb = inode->i_sb;
		iput(inode);
	} else {
		iput(inode);
		error = -EINVAL;
		goto out_sem;
	}
	error = do_umount_sb(sb);
	if (!error)
		pr_info("umount %s\n", name_copy);
out_sem:
	up(&sb_sem);
	putname(name_copy);
	return error;
}

int sys_umount2(char *name, int flags)
{
	return sys_umount(name);
}

struct dirent_name_capture {
	char name[NAME_MAX + 1];
	ino_t target_ino;
	int found;
};

static int capture_dirent_one(void *dirent, char *name, int namelen,
			      off_t offset, ino_t d_ino, unsigned char d_type)
{
	struct dirent_name_capture *cap = dirent;
	size_t copy_len = (size_t)namelen;

	(void)offset;
	(void)d_type;
	if (d_ino != cap->target_ino)
		return 0;
	if ((namelen == 1 && name[0] == '.') ||
	    (namelen == 2 && name[0] == '.' && name[1] == '.'))
		return 0;
	if (copy_len >= sizeof(cap->name))
		copy_len = sizeof(cap->name) - 1;
	memcpy(cap->name, name, copy_len);
	cap->name[copy_len] = '\0';
	cap->found = 1;
	return 1;
}

static int find_dirent_name_kernel(struct inode *dir, ino_t ino,
				   char *out, size_t out_size)
{
	struct file *f;
	int err = -ENOENT;

	f = get_empty_file();
	if (!f)
		return -ENOMEM;
	f->f_inode = dir;
	f->f_pos = 0;
	f->f_mode = S_IFDIR;
	f->f_op = dir->i_fop;
	f->f_flags = O_RDONLY;
	if (!f->f_op || !f->f_op->readdir) {
		err = -ENOTDIR;
		goto out_file;
	}

	for (;;) {
		struct dirent_name_capture cap = {0};
		long prev_pos = f->f_pos;

		cap.target_ino = ino;
		err = f->f_op->readdir(dir, f, &cap, capture_dirent_one);
		if (err < 0)
			break;
		if (cap.found) {
			size_t len = strlen(cap.name);

			if (len + 1 > out_size) {
				err = -ENAMETOOLONG;
				break;
			}
			memcpy(out, cap.name, len + 1);
			err = 0;
			break;
		}
		if (f->f_pos == prev_pos) {
			err = -ENOENT;
			break;
		}
	}

out_file:
	f->f_inode = NULL;
	f->f_op = NULL;
	put_file(f);
	return err;
}

static int build_mount_relpath(struct inode *target, struct inode *root,
			       char **result)
{
	char *page;
	char *cursor;
	struct inode *cur;
	int err = 0;

	page = (char *)zero_page_alloc();
	if (!page)
		return -ENOMEM;
	cursor = page + PAGE_SIZE - 1;
	*cursor = '\0';

	cur = target;
	iref(cur);
	while (cur != root) {
		struct inode *parent = NULL;
		char comp[NAME_MAX + 1];
		ino_t child_ino = cur->i_ino;
		size_t comp_len;

		if (cur->i_sb != root->i_sb) {
			iput(cur);
			err = -EINVAL;
			goto out;
		}
		err = lookup(cur, "..", 2, &parent);
		if (err || !parent) {
			if (!err)
				err = -ENOENT;
			goto out;
		}
		if (parent == cur) {
			iput(parent);
			err = -EINVAL;
			goto out;
		}
		err = find_dirent_name_kernel(parent, child_ino,
					      comp, sizeof(comp));
		if (err) {
			iput(parent);
			goto out;
		}
		comp_len = strlen(comp);
		if ((size_t)(cursor - page) < comp_len + 1) {
			iput(parent);
			err = -ENAMETOOLONG;
			goto out;
		}
		cursor -= comp_len;
		memcpy(cursor, comp, comp_len);
		*--cursor = '/';
		cur = parent;
	}
	iput(cur);

	if (*cursor == '\0')
		*--cursor = '/';
	{
		size_t total = (size_t)((page + PAGE_SIZE) - cursor);
		char *copy = kmalloc(total);

		if (!copy) {
			err = -ENOMEM;
			goto out;
		}
		memcpy(copy, cursor, total);
		*result = copy;
	}

out:
	page_free((unsigned long)page);
	return err;
}

struct fs_struct_ref {
	struct fs_struct *fs;
};

static void migrate_task_fs_roots(struct inode *old_root, struct inode *new_root)
{
	size_t cap = 64;
	struct fs_struct_ref *seen = NULL;
	unsigned long pre_refs = 0;
	unsigned long swapped = 0;
	unsigned long flags;

	for (;;) {
		size_t count = 0;
		int need_more = 0;
		struct task_struct *p;

		seen = kmalloc(cap * sizeof(*seen));
		if (!seen)
			hang("pivot_root: out of memory migrating task fs");

		pre_refs = cap * 2;
		for (unsigned long r = 0; r < pre_refs; r++)
			iref(new_root);

		spin_lock_irqsave(&tasklist_lock, flags);
		p = &init_task;
		do {
			struct fs_struct *fs = p->fs;
			int dup = 0;

			if (!fs)
				continue;
			for (size_t j = 0; j < count; j++) {
				if (seen[j].fs == fs) {
					dup = 1;
					break;
				}
			}
			if (dup)
				continue;
			if (count >= cap) {
				need_more = 1;
				break;
			}
			seen[count++].fs = fs;
		} while ((p = p->next_task) != &init_task);

		if (!need_more) {
			for (size_t j = 0; j < count; j++) {
				struct fs_struct *fs = seen[j].fs;

				if (fs->root == old_root) {
					fs->root = new_root;
					swapped++;
				}
				if (fs->pwd == old_root) {
					fs->pwd = new_root;
					swapped++;
				}
			}
		}
		spin_unlock_irqrestore(&tasklist_lock, flags);

		kfree(seen);
		seen = NULL;

		for (unsigned long r = swapped; r < pre_refs; r++)
			iput(new_root);

		if (!need_more)
			break;
		cap *= 2;
	}

	for (unsigned long r = 0; r < swapped; r++)
		iput(old_root);
}

static int rebase_mountpoints_for_pivot(struct super_block *old_sb,
					struct super_block *new_sb,
					const char *new_root_mp,
					const char *old_root_mp)
{
	char *updated[NR_SUPER] = {0};
	size_t new_mp_len = strlen(new_root_mp);
	size_t old_mp_len = strlen(old_root_mp);
	int i;

	for (i = 0; i < NR_SUPER; i++) {
		struct super_block *sb = &all[i];
		const char *mp;

		if (!sb->s_mounted || !sb->s_fsname ||
		    sb == old_sb || sb == new_sb || !sb->s_mountpoint)
			continue;
		mp = sb->s_mountpoint;
		if (new_mp_len > 1 &&
		    !strncmp(mp, new_root_mp, new_mp_len) &&
		    (mp[new_mp_len] == '/' || mp[new_mp_len] == '\0')) {
			const char *rest = mp + new_mp_len;
			size_t len = (*rest ? strlen(rest) : 1) + 1;

			updated[i] = kmalloc(len);
			if (!updated[i])
				goto nomem;
			if (*rest)
				memcpy(updated[i], rest, len);
			else {
				updated[i][0] = '/';
				updated[i][1] = '\0';
			}
		} else if (mp[0] == '/') {
			size_t rest_len = (mp[1] == '\0') ? 0 : strlen(mp);
			size_t len = old_mp_len + rest_len + 1;

			updated[i] = kmalloc(len);
			if (!updated[i])
				goto nomem;
			memcpy(updated[i], old_root_mp, old_mp_len);
			if (rest_len)
				memcpy(updated[i] + old_mp_len, mp, rest_len + 1);
			else
				updated[i][old_mp_len] = '\0';
		}
	}

	for (i = 0; i < NR_SUPER; i++) {
		if (!updated[i])
			continue;
		kfree(all[i].s_mountpoint);
		all[i].s_mountpoint = updated[i];
	}
	return 0;

nomem:
	for (i = 0; i < NR_SUPER; i++)
		if (updated[i])
			kfree(updated[i]);
	return -ENOMEM;
}

int sys_pivot_root(const char *new_root, const char *put_old)
{
	char *new_kname = NULL;
	char *put_kname = NULL;
	struct inode *new_i = NULL;
	struct inode *put_i = NULL;
	struct inode *old_root;
	struct inode *old_covered;
	struct super_block *old_sb;
	struct super_block *new_sb;
	char *new_mp = NULL;
	char *old_mp = NULL;
	int error;

	error = getname(new_root, &new_kname);
	if (error)
		return error;
	error = getname(put_old, &put_kname);
	if (error) {
		putname(new_kname);
		return error;
	}

	down(&sb_sem);

	error = _namei(new_kname, NULL, &new_i, 1);
	if (error)
		goto out_sem;
	error = _namei(put_kname, NULL, &put_i, 1);
	if (error) {
		iput(new_i);
		goto out_sem;
	}

	if (!S_ISDIR(new_i->i_mode) || !S_ISDIR(put_i->i_mode)) {
		error = -ENOTDIR;
		goto out_inodes;
	}

	old_root = current->fs->root;
	if (!old_root || !old_root->i_sb) {
		error = -EINVAL;
		goto out_inodes;
	}
	old_sb = old_root->i_sb;
	if (old_sb->s_covered || old_sb->s_mounted != old_root) {
		error = -EINVAL;
		goto out_inodes;
	}
	if (current->fs->pwd != new_i && current->fs->pwd != old_root) {
		/* Allow any cwd; only current->fs->root must be global root. */
	}

	new_sb = new_i->i_sb;
	if (!new_sb || new_sb == old_sb ||
	    !new_sb->s_covered || new_sb->s_mounted != new_i) {
		error = -EINVAL;
		goto out_inodes;
	}

	if (put_i->i_sb != new_sb || put_i == new_i) {
		error = -EINVAL;
		goto out_inodes;
	}
	if (put_i->i_mount || put_i->i_count != 1) {
		error = -EBUSY;
		goto out_inodes;
	}

	new_mp = kmalloc(2);
	if (!new_mp) {
		error = -ENOMEM;
		goto out_inodes;
	}
	new_mp[0] = '/';
	new_mp[1] = '\0';

	error = build_mount_relpath(put_i, new_i, &old_mp);
	if (error) {
		kfree(new_mp);
		goto out_inodes;
	}

	if (new_sb->s_mountpoint) {
		error = rebase_mountpoints_for_pivot(old_sb, new_sb,
						     new_sb->s_mountpoint,
						     old_mp);
		if (error) {
			kfree(new_mp);
			kfree(old_mp);
			goto out_inodes;
		}
	}

	old_covered = new_sb->s_covered;
	old_covered->i_mount = NULL;
	new_sb->s_covered = NULL;
	iput(old_covered);

	/* Consumes namei's reference on put_i, matching do_mount(). */
	put_i->i_mount = old_sb->s_mounted;
	old_sb->s_covered = put_i;
	put_i = NULL;

	if (new_sb->s_mountpoint)
		kfree(new_sb->s_mountpoint);
	new_sb->s_mountpoint = new_mp;

	if (old_sb->s_mountpoint)
		kfree(old_sb->s_mountpoint);
	old_sb->s_mountpoint = old_mp;

	ROOT_DEV = new_sb->s_dev;

	migrate_task_fs_roots(old_root, new_i);

	pr_info("pivot_root new_dev=%x put_old=%s\n",
		new_sb->s_dev, old_sb->s_mountpoint);
	iput(new_i);
	error = 0;
	goto out_sem;

out_inodes:
	if (put_i)
		iput(put_i);
	if (new_i)
		iput(new_i);
out_sem:
	up(&sb_sem);
	putname(put_kname);
	putname(new_kname);
	return error;
}

int get_mount_super(int index, struct super_block **sb)
{
	if (index < 0 || index >= NR_SUPER || !sb)
		return -EINVAL;
	if (!all[index].s_mounted || !all[index].s_fsname)
		return -ENOENT;
	*sb = &all[index];
	return 0;
}

int get_nr_mounts(void)
{
	int count = 0;
	int i;

	for (i = 0; i < NR_SUPER; i++)
		if (all[i].s_mounted && all[i].s_fsname)
			count++;
	return count;
}
