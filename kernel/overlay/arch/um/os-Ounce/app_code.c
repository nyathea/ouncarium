// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Which code of apps runs. The program outside notes the addresses that run often, and makes
 * faster code for them that it uses the next time. Only Linux knows which file is at an
 * address, and only Linux can read it. A file stays open here for as long as a process has
 * it mapped, and a little longer.
 */
#include <linux/err.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/magic.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/pagemap.h>
#include <linux/printk.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <os.h>
#include "host/uml_ounce_host.h"

#define MOST_FILES 64
#define MOST_STARTS 6
/* Android gives its processes a number: the one on the screen 0, the one before it 700, and
 * more to those that it only keeps in case they are wanted again. */
#define NOT_IN_USE 700

void ounce_note_code(const unsigned long long *places, unsigned int count);
void ounce_say_where(unsigned long place);

static struct app_file {
	struct file *file;
	/* The first page of the code, as the first process had it. */
	pgoff_t first;
} files[MOST_FILES];
/* Taken inside of mmap_lock. */
static DEFINE_MUTEX(files_lock);

/* A library's parts are mapped one after another, the one with its beginning first. */
static unsigned int find_starts(struct mm_struct *mm, struct vm_area_struct *code,
				unsigned long long *starts)
{
	struct file *file = code->vm_file;
	pgoff_t last = code->vm_pgoff;
	unsigned int count = 0;
	struct vm_area_struct *vma = code;
	VMA_ITERATOR(before, mm, code->vm_start);

	starts[count++] = (unsigned long long)last << PAGE_SHIFT;
	for (int i = 0; i < 2 * MOST_STARTS && count < MOST_STARTS; i++) {
		vma = vma_prev(&before);
		if (!vma)
			break;
		if (!vma->vm_file || file_inode(vma->vm_file) != file_inode(file))
			continue;
		if (vma->vm_pgoff >= last)
			break;
		last = vma->vm_pgoff;
		starts[count++] = (unsigned long long)last << PAGE_SHIFT;
	}
	return count;
}

static int file_of(struct mm_struct *mm, struct vm_area_struct *vma)
{
	struct inode *inode = file_inode(vma->vm_file);
	unsigned long long starts[MOST_STARTS];
	char text[256], *path;
	int unused = -1;

	for (int i = 0; i < MOST_FILES; i++) {
		if (!files[i].file)
			unused = unused < 0 ? i : unused;
		else if (file_inode(files[i].file) == inode &&
			 files[i].first == vma->vm_pgoff)
			return i;
	}
	if (unused < 0 || !(vma->vm_file->f_mode & FMODE_READ))
		return -1;
	/* Within the disk: apps that were installed, and nothing else. */
	path = dentry_path_raw(vma->vm_file->f_path.dentry, text, sizeof(text));
	if (IS_ERR(path) || !str_has_prefix(path, "/app/"))
		return -1;
	files[unused].file = get_file(vma->vm_file);
	files[unused].first = vma->vm_pgoff;
	ounce_app_code_found(unused, path, starts, find_starts(mm, vma, starts));
	return unused;
}

void ounce_note_code(const unsigned long long *places, unsigned int count)
{
	struct mm_struct *mm = current->mm;

	if (!mm || mmap_read_lock_killable(mm))
		return;
	mutex_lock(&files_lock);
	for (unsigned int i = 0; i < count; i++) {
		struct vm_area_struct *vma = vma_lookup(mm, places[i]);
		int file;

		if (!vma || !vma->vm_file || !(vma->vm_flags & VM_EXEC) ||
		    file_inode(vma->vm_file)->i_sb->s_magic != EXT4_SUPER_MAGIC)
			continue;
		file = file_of(mm, vma);
		if (file >= 0)
			ounce_app_code_ran(file, places[i] - vma->vm_start +
				((unsigned long long)vma->vm_pgoff << PAGE_SHIFT));
	}
	mutex_unlock(&files_lock);
	mmap_read_unlock(mm);
}

void ounce_say_where(unsigned long place)
{
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;

	if (!mm || mmap_read_lock_killable(mm))
		return;
	vma = vma_lookup(mm, place);
	if (vma && vma->vm_file)
		pr_err("%s (%d, thread %d): 0x%lx is at 0x%llx of %pD4\n",
		       current->group_leader->comm, current->tgid, current->pid, place,
		       (unsigned long long)(place - vma->vm_start) +
				((unsigned long long)vma->vm_pgoff << PAGE_SHIFT),
		       vma->vm_file);
	else
		pr_err("%s (%d, thread %d): 0x%lx is in %s\n",
		       current->group_leader->comm, current->tgid, current->pid, place,
		       vma ? "memory without a file" : "no mapping");
	mmap_read_unlock(mm);
}

static long long use_of(const struct app_file *one)
{
	struct address_space *mapping = one->file->f_mapping;
	struct vm_area_struct *vma;
	long long use = OUNCE_CODE_UNUSED;

	i_mmap_lock_read(mapping);
	vma_interval_tree_foreach(vma, &mapping->i_mmap, one->first, one->first) {
		struct task_struct *owner;

		if (!(vma->vm_flags & VM_EXEC))
			continue;
		rcu_read_lock();
		owner = rcu_dereference(vma->vm_mm->owner);
		use = OUNCE_CODE_BEHIND;
		if (owner && READ_ONCE(owner->signal->oom_score_adj) < NOT_IN_USE)
			use = OUNCE_CODE_USED + 256LL * owner->tgid;
		rcu_read_unlock();
		if (use != OUNCE_CODE_BEHIND)
			break;
	}
	i_mmap_unlock_read(mapping);
	return use;
}

static long long read_code(struct file *file, const struct ounce_code_request *request)
{
	loff_t at = request->at;
	unsigned long done = 0;

	while (done < request->length) {
		ssize_t bytes = __kernel_read(file, request->into + done,
					      min_t(unsigned long, request->length - done, SZ_256K),
					      &at);
		if (bytes < 0)
			return bytes;
		if (!bytes)
			break;
		done += bytes;
		cond_resched();
	}
	return done;
}

static long long answer(const struct ounce_code_request *request)
{
	struct app_file *one = &files[request->file % MOST_FILES];
	struct file *file = NULL;
	long long result = -ENOENT;

	mutex_lock(&files_lock);
	if (one->file) {
		switch (request->what) {
		case OUNCE_CODE_READ:
			file = get_file(one->file);
			break;
		case OUNCE_CODE_LOOK:
			result = use_of(one);
			break;
		case OUNCE_CODE_FORGET:
			result = use_of(one) == OUNCE_CODE_UNUSED;
			if (result) {
				file = one->file;
				one->file = NULL;
			}
			break;
		}
	}
	mutex_unlock(&files_lock);
	if (request->what == OUNCE_CODE_READ && file)
		result = read_code(file, request);
	if (file)
		fput(file);
	return result;
}

static void serve(struct work_struct *work)
{
	struct ounce_code_request request;

	while (ounce_app_code_next(&request))
		ounce_app_code_done(answer(&request));
}
static DECLARE_WORK(serving, serve);

static irqreturn_t asked(int irq, void *data)
{
	int fd = (int)(long)data;
	char bytes[16];

	while (os_read_file(fd, bytes, sizeof(bytes)) > 0)
		;
	queue_work(system_unbound_wq, &serving);
	return IRQ_HANDLED;
}

static int __init app_code_init(void)
{
	int irq, fd = ounce_app_code_reader();

	if (fd < 0)
		return 0;
	irq = um_request_irq(UM_IRQ_ALLOC, fd, IRQ_READ, asked, 0, "app-code",
			     (void *)(long)fd);
	if (irq < 0)
		pr_err("app code: no interrupt, error %d\n", -irq);
	return 0;
}
late_initcall(app_code_init);
