#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/random.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/workqueue.h>

#define PROC_NAME "tsulab"
#define WQ_NAME "task_queue"

#define MIN_ACTIVE_WORKERS 2U
#define MAX_ACTIVE_WORKERS 4U

#define MIN_RANDOM_STAGES 3U
#define MAX_RANDOM_STAGES 6U
#define MIN_STAGE_MS 1000U
#define MAX_RANDOM_STAGE_MS 2000U

#define MAX_CMD_LEN 128U
#define MAX_BATCH_WORKS 64U
#define MAX_EXPLICIT_STAGES 100U
#define MAX_EXPLICIT_DELAY_MS 60000U

enum work_state {
	WORK_STATE_QUEUED = 0,
	WORK_STATE_RUNNING,
	WORK_STATE_COMPLETED,
	WORK_STATE_CANCELED
};

struct lab_work {
	struct work_struct work;
	struct list_head list;
	unsigned int id;
	unsigned int stages;
	unsigned int completed;
	unsigned int stage_ms;
	enum work_state state;
	atomic_t cancel_requested;
};

static struct workqueue_struct *task_wq;
static struct proc_dir_entry *proc_file;
static unsigned int queue_max_active;
static unsigned int next_work_id = 1;

static LIST_HEAD(works_list);
static DEFINE_MUTEX(works_lock);
static DEFINE_MUTEX(cmd_lock);

static const char *work_state_str(enum work_state state)
{
	switch (state) {
	case WORK_STATE_QUEUED:
		return "QUEUED";
	case WORK_STATE_RUNNING:
		return "RUNNING";
	case WORK_STATE_COMPLETED:
		return "COMPLETED";
	case WORK_STATE_CANCELED:
		return "CANCELED";
	default:
		return "UNKNOWN";
	}
}

static unsigned int random_u32_range(unsigned int min_val, unsigned int max_val)
{
	u32 val;

	get_random_bytes(&val, sizeof(val));
	return min_val + (val % (max_val - min_val + 1U));
}

static unsigned int determine_max_active(void)
{
	unsigned int cpus;

	cpus = num_online_cpus();
	if (cpus < MIN_ACTIVE_WORKERS)
		return MIN_ACTIVE_WORKERS;
	if (cpus > MAX_ACTIVE_WORKERS)
		return MAX_ACTIVE_WORKERS;
	return cpus;
}

static void lab_work_handler(struct work_struct *work)
{
	struct lab_work *item;
	unsigned int stage;
	unsigned int done_stages;
	bool canceled;

	item = container_of(work, struct lab_work, work);
	canceled = false;

	if (atomic_read(&item->cancel_requested)) {
		mutex_lock(&works_lock);
		item->state = WORK_STATE_CANCELED;
		mutex_unlock(&works_lock);
		pr_info("task_queue: work %u canceled before stage 1 (0/%u stages)\n",
			item->id, item->stages);
		return;
	}

	mutex_lock(&works_lock);
	item->state = WORK_STATE_RUNNING;
	mutex_unlock(&works_lock);

	pr_info("task_queue: work %u started on %s (stages=%u, delay=%u ms)\n",
		item->id, current->comm, item->stages, item->stage_ms);

	for (stage = 0; stage < item->stages; ++stage) {
		if (atomic_read(&item->cancel_requested)) {
			canceled = true;
			break;
		}

		pr_info("task_queue: work %u [%s]: stage %u/%u\n",
			item->id, current->comm, stage + 1U, item->stages);

		msleep(item->stage_ms);

		mutex_lock(&works_lock);
		item->completed = stage + 1U;
		mutex_unlock(&works_lock);
	}

	mutex_lock(&works_lock);
	item->state = canceled ? WORK_STATE_CANCELED : WORK_STATE_COMPLETED;
	done_stages = item->completed;
	mutex_unlock(&works_lock);

	if (canceled)
		pr_info("task_queue: work %u canceled (%u/%u stages)\n",
			item->id, done_stages, item->stages);
	else
		pr_info("task_queue: work %u finished (%u/%u stages)\n",
			item->id, done_stages, item->stages);
}

static int enqueue_work_item(unsigned int stages, unsigned int stage_ms)
{
	struct lab_work *item;
	bool queued;

	item = kzalloc(sizeof(*item), GFP_KERNEL);
	if (!item)
		return -ENOMEM;

	INIT_WORK(&item->work, lab_work_handler);
	INIT_LIST_HEAD(&item->list);
	item->stages = stages;
	item->completed = 0U;
	item->stage_ms = stage_ms;
	item->state = WORK_STATE_QUEUED;
	atomic_set(&item->cancel_requested, 0);

	mutex_lock(&works_lock);
	item->id = next_work_id++;
	list_add_tail(&item->list, &works_list);
	mutex_unlock(&works_lock);

	pr_info("task_queue: work %u queued (stages=%u, delay=%u ms)\n",
		item->id, item->stages, item->stage_ms);

	queued = queue_work(task_wq, &item->work);
	if (!queued) {
		mutex_lock(&works_lock);
		list_del(&item->list);
		mutex_unlock(&works_lock);
		pr_err("task_queue: failed to queue work %u\n", item->id);
		kfree(item);
		return -EINVAL;
	}

	return 0;
}

static int enqueue_random_works(unsigned int count)
{
	unsigned int i;
	unsigned int stages;
	unsigned int stage_ms;
	int ret;

	for (i = 0; i < count; ++i) {
		stages = random_u32_range(MIN_RANDOM_STAGES, MAX_RANDOM_STAGES);
		stage_ms = random_u32_range(MIN_STAGE_MS, MAX_RANDOM_STAGE_MS);
		ret = enqueue_work_item(stages, stage_ms);
		if (ret)
			return ret;
	}

	return 0;
}

static void cancel_and_free_all_works(unsigned int *out_total,
				      unsigned int *out_completed,
				      unsigned int *out_canceled)
{
	LIST_HEAD(cleanup_list);
	struct lab_work *item;
	struct lab_work *tmp;
	unsigned int total = 0U;
	unsigned int completed = 0U;
	unsigned int canceled = 0U;
	bool was_pending;

	mutex_lock(&works_lock);
	list_for_each_entry(item, &works_list, list)
		atomic_set(&item->cancel_requested, 1);
	list_splice_init(&works_list, &cleanup_list);
	mutex_unlock(&works_lock);

	list_for_each_entry_safe(item, tmp, &cleanup_list, list) {
		was_pending = cancel_work_sync(&item->work);
		if (was_pending)
			item->state = WORK_STATE_CANCELED;

		pr_info("task_queue: unload work %u: %s (%u/%u stages)\n",
			item->id,
			work_state_str(item->state),
			item->completed,
			item->stages);

		total++;
		if (item->state == WORK_STATE_COMPLETED)
			completed++;
		else
			canceled++;

		list_del(&item->list);
		kfree(item);
	}

	if (out_total)
		*out_total = total;
	if (out_completed)
		*out_completed = completed;
	if (out_canceled)
		*out_canceled = canceled;
}

static void cancel_one_work_sync(struct lab_work *item)
{
	bool was_pending;

	was_pending = cancel_work_sync(&item->work);
	if (was_pending) {
		mutex_lock(&works_lock);
		item->state = WORK_STATE_CANCELED;
		mutex_unlock(&works_lock);
		pr_info("task_queue: work %u canceled before start (0/%u stages)\n",
			item->id, item->stages);
	}
}

static void teardown_workqueue(unsigned int *total, unsigned int *completed,
			       unsigned int *canceled)
{
	cancel_and_free_all_works(total, completed, canceled);
	flush_workqueue(task_wq);
	destroy_workqueue(task_wq);
	task_wq = NULL;
}

static int cancel_work_by_id(unsigned int target_id)
{
	struct lab_work *item;
	struct lab_work *found = NULL;
	bool active = false;

	mutex_lock(&works_lock);
	list_for_each_entry(item, &works_list, list) {
		if (item->id == target_id) {
			found = item;
			if (item->state == WORK_STATE_QUEUED ||
			    item->state == WORK_STATE_RUNNING) {
				atomic_set(&item->cancel_requested, 1);
				active = true;
			}
			break;
		}
	}
	mutex_unlock(&works_lock);

	if (!found)
		return -ENOENT;

	if (active)
		cancel_one_work_sync(found);
	return 0;
}

static void cancel_all_active_works(void)
{
	struct lab_work *item;
	struct lab_work *target;

	mutex_lock(&works_lock);
	list_for_each_entry(item, &works_list, list) {
		if (item->state == WORK_STATE_QUEUED ||
		    item->state == WORK_STATE_RUNNING)
			atomic_set(&item->cancel_requested, 1);
	}

	while (true) {
		target = NULL;
		list_for_each_entry(item, &works_list, list) {
			if (item->state == WORK_STATE_QUEUED ||
			    item->state == WORK_STATE_RUNNING) {
				target = item;
				break;
			}
		}
		mutex_unlock(&works_lock);

		if (!target)
			break;

		cancel_one_work_sync(target);
		mutex_lock(&works_lock);
	}
}

static unsigned int clear_finished_works(void)
{
	LIST_HEAD(to_free);
	struct lab_work *item;
	struct lab_work *tmp;
	unsigned int cleared = 0U;

	mutex_lock(&works_lock);
	list_for_each_entry_safe(item, tmp, &works_list, list) {
		if (item->state == WORK_STATE_COMPLETED ||
		    item->state == WORK_STATE_CANCELED) {
			list_move_tail(&item->list, &to_free);
		}
	}
	mutex_unlock(&works_lock);

	list_for_each_entry_safe(item, tmp, &to_free, list) {
		flush_work(&item->work);
		list_del(&item->list);
		kfree(item);
		cleared++;
	}

	pr_info("task_queue: cleared %u finished works\n", cleared);
	return cleared;
}

static char *next_token(char **cursor)
{
	char *start;
	char *p;

	start = skip_spaces(*cursor);
	if (*start == '\0') {
		*cursor = start;
		return NULL;
	}

	p = start;
	while (*p != '\0' && !isspace((unsigned char)*p))
		p++;

	if (*p != '\0') {
		*p = '\0';
		p++;
	}

	*cursor = p;
	return start;
}

static int execute_command(char *cmd_line)
{
	char *cursor = cmd_line;
	char *op;
	char *arg1;
	char *arg2;
	unsigned int val1;
	unsigned int val2;
	int ret;

	op = next_token(&cursor);
	if (!op)
		return 0;

	if (strcmp(op, "start") == 0) {
		arg1 = next_token(&cursor);
		if (!arg1) {
			return enqueue_random_works(1U);
		}
		if (next_token(&cursor))
			return -EINVAL;
		ret = kstrtouint(arg1, 10, &val1);
		if (ret || val1 < 1U || val1 > MAX_BATCH_WORKS)
			return -EINVAL;
		return enqueue_random_works(val1);
	}

	if (strcmp(op, "add") == 0) {
		arg1 = next_token(&cursor);
		if (!arg1)
			return -EINVAL;
		ret = kstrtouint(arg1, 10, &val1);
		if (ret || val1 < 1U || val1 > MAX_EXPLICIT_STAGES)
			return -EINVAL;

		arg2 = next_token(&cursor);
		if (!arg2) {
			val2 = MIN_STAGE_MS;
		} else {
			if (next_token(&cursor))
				return -EINVAL;
			ret = kstrtouint(arg2, 10, &val2);
			if (ret || val2 < MIN_STAGE_MS ||
			    val2 > MAX_EXPLICIT_DELAY_MS)
				return -EINVAL;
		}
		return enqueue_work_item(val1, val2);
	}

	if (strcmp(op, "cancel") == 0) {
		arg1 = next_token(&cursor);
		if (!arg1 || next_token(&cursor))
			return -EINVAL;
		ret = kstrtouint(arg1, 10, &val1);
		if (ret || val1 < 1U)
			return -EINVAL;
		return cancel_work_by_id(val1);
	}

	if (strcmp(op, "cancel_all") == 0 || strcmp(op, "stop") == 0) {
		if (next_token(&cursor))
			return -EINVAL;
		cancel_all_active_works();
		return 0;
	}

	if (strcmp(op, "clear") == 0) {
		if (next_token(&cursor))
			return -EINVAL;
		clear_finished_works();
		return 0;
	}

	return -EINVAL;
}

static int procfile_show(struct seq_file *m, void *v)
{
	struct lab_work *item;
	unsigned int total = 0U;
	unsigned int queued = 0U;
	unsigned int running = 0U;
	unsigned int completed = 0U;
	unsigned int canceled = 0U;

	mutex_lock(&works_lock);
	list_for_each_entry(item, &works_list, list) {
		total++;
		switch (item->state) {
		case WORK_STATE_QUEUED:
			queued++;
			break;
		case WORK_STATE_RUNNING:
			running++;
			break;
		case WORK_STATE_COMPLETED:
			completed++;
			break;
		case WORK_STATE_CANCELED:
			canceled++;
			break;
		}
	}

	seq_printf(m,
		   "Workqueue: %s (WQ_UNBOUND, max_active=%u)\n"
		   "Summary: total=%u, queued=%u, running=%u, completed=%u, canceled=%u\n\n"
		   "Works:\n",
		   WQ_NAME, queue_max_active,
		   total, queued, running, completed, canceled);

	if (list_empty(&works_list)) {
		seq_puts(m, "  (none)\n");
	} else {
		list_for_each_entry(item, &works_list, list) {
			seq_printf(m,
				   "  id=%u state=%-9s stage=%u/%u delay_ms=%u\n",
				   item->id,
				   work_state_str(item->state),
				   item->completed,
				   item->stages,
				   item->stage_ms);
		}
	}
	mutex_unlock(&works_lock);

	seq_puts(m,
		 "\nCommands: start [N] | add <stages> [delay_ms] | cancel <id> | cancel_all | stop | clear\n");

	return 0;
}

static int procfile_open(struct inode *inode, struct file *file)
{
	return single_open(file, procfile_show, NULL);
}

static ssize_t procfile_write(struct file *file, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	char kbuf[MAX_CMD_LEN];
	char *trimmed;
	int ret;

	if (count == 0)
		return 0;
	if (count >= sizeof(kbuf))
		return -EINVAL;

	if (copy_from_user(kbuf, ubuf, count))
		return -EFAULT;

	kbuf[count] = '\0';
	trimmed = strim(kbuf);
	if (*trimmed == '\0') {
		*ppos += count;
		return count;
	}

	mutex_lock(&cmd_lock);
	ret = execute_command(trimmed);
	mutex_unlock(&cmd_lock);

	if (ret) {
		pr_warn("task_queue: command failed (%d)\n", ret);
		return ret;
	}

	*ppos += count;
	return count;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops proc_file_ops = {
	.proc_open = procfile_open,
	.proc_read = seq_read,
	.proc_write = procfile_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};
#else
static const struct file_operations proc_file_ops = {
	.open = procfile_open,
	.read = seq_read,
	.write = procfile_write,
	.llseek = seq_lseek,
	.release = single_release,
};
#endif

static int __init task_queue_init(void)
{
	unsigned int initial_count;
	int ret;

	queue_max_active = determine_max_active();
	task_wq = alloc_workqueue(WQ_NAME, WQ_UNBOUND, (int)queue_max_active);
	if (!task_wq) {
		pr_err("task_queue: failed to allocate workqueue\n");
		return -ENOMEM;
	}

	proc_file = proc_create(PROC_NAME, 0644, NULL, &proc_file_ops);
	if (!proc_file) {
		pr_err("task_queue: failed to create /proc/%s\n", PROC_NAME);
		destroy_workqueue(task_wq);
		task_wq = NULL;
		return -ENOMEM;
	}

	initial_count = random_u32_range(queue_max_active + 1U,
					 queue_max_active + 3U);

	pr_info("Welcome to the Tomsk State University\n");
	pr_info("task_queue: workqueue '%s' created (max_active=%u), queuing %u initial works\n",
		WQ_NAME, queue_max_active, initial_count);

	ret = enqueue_random_works(initial_count);
	if (ret) {
		pr_err("task_queue: failed to queue initial works (%d)\n", ret);
		proc_remove(proc_file);
		proc_file = NULL;
		teardown_workqueue(NULL, NULL, NULL);
		return ret;
	}

	return 0;
}

static void __exit task_queue_exit(void)
{
	unsigned int total = 0U;
	unsigned int completed = 0U;
	unsigned int canceled = 0U;

	proc_remove(proc_file);
	proc_file = NULL;

	teardown_workqueue(&total, &completed, &canceled);

	pr_info("task_queue: workqueue '%s' destroyed (total=%u, completed=%u, canceled=%u)\n",
		WQ_NAME, total, completed, canceled);
	pr_info("Tomsk State University forever!\n");
}

module_init(task_queue_init);
module_exit(task_queue_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Linux kernel module with workqueue and /proc/tsulab control");
