#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <linux/version.h>

#define PROC_NAME "tsulab"
#define TOMSK_TZ_OFFSET_SEC (7 * 3600)

struct session_target {
	const char *name;
	time64_t timestamp;
};

static struct proc_dir_entry *proc_file;

static struct session_target get_next_session(time64_t now)
{
	struct tm tm_now;
	unsigned int year;
	time64_t winter_cur;
	time64_t summer_cur;
	time64_t winter_next;
	struct session_target target;

	time64_to_tm(now, TOMSK_TZ_OFFSET_SEC, &tm_now);
	year = (unsigned int)(tm_now.tm_year + 1900);

	/*
	 * Start dates of TSU exam sessions (00:00:00 Tomsk time, UTC+7):
	 * winter session on January 9, summer session on June 10.
	 */
	winter_cur = mktime64(year, 1, 9, 0, 0, 0) - TOMSK_TZ_OFFSET_SEC;
	summer_cur = mktime64(year, 6, 10, 0, 0, 0) - TOMSK_TZ_OFFSET_SEC;
	winter_next = mktime64(year + 1, 1, 9, 0, 0, 0) - TOMSK_TZ_OFFSET_SEC;

	if (now < winter_cur) {
		target.name = "winter";
		target.timestamp = winter_cur;
	} else if (now < summer_cur) {
		target.name = "summer";
		target.timestamp = summer_cur;
	} else {
		target.name = "winter";
		target.timestamp = winter_next;
	}

	return target;
}

static u64 get_uptime_seconds(void)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 18, 0)
	return (u64)ktime_get_boottime_seconds();
#else
	struct timespec64 ts;

	get_monotonic_boottime64(&ts);
	return (u64)ts.tv_sec;
#endif
}

static int procfile_show(struct seq_file *m, void *v)
{
	time64_t now;
	struct session_target target;
	struct tm target_tm;
	u64 remaining;
	u64 days;
	u32 rem_sec;
	u32 hours;
	u32 minutes;
	u32 seconds;
	u64 uptime_sec;

	now = ktime_get_real_seconds();
	target = get_next_session(now);
	time64_to_tm(target.timestamp, TOMSK_TZ_OFFSET_SEC, &target_tm);

	remaining = (target.timestamp > now) ? (u64)(target.timestamp - now) : 0;
	days = div_u64_rem(remaining, 86400U, &rem_sec);
	hours = rem_sec / 3600U;
	rem_sec %= 3600U;
	minutes = rem_sec / 60U;
	seconds = rem_sec % 60U;

	uptime_sec = get_uptime_seconds();

	seq_printf(m,
		   "Next TSU session (%s, %02d.%02d.%04ld 00:00 UTC+7): "
		   "%llu seconds remaining (%llud %02uh %02um %02us)\n"
		   "System uptime: %llu seconds\n",
		   target.name,
		   target_tm.tm_mday,
		   target_tm.tm_mon + 1,
		   target_tm.tm_year + 1900L,
		   (unsigned long long)remaining,
		   (unsigned long long)days,
		   hours,
		   minutes,
		   seconds,
		   (unsigned long long)uptime_sec);

	return 0;
}

static int procfile_open(struct inode *inode, struct file *file)
{
	return single_open(file, procfile_show, NULL);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops proc_file_ops = {
	.proc_open = procfile_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};
#else
static const struct file_operations proc_file_ops = {
	.open = procfile_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};
#endif

static int __init tsulab_init(void)
{
	proc_file = proc_create(PROC_NAME, 0444, NULL, &proc_file_ops);
	if (!proc_file) {
		pr_err("Failed to create /proc/%s\n", PROC_NAME);
		return -ENOMEM;
	}

	pr_info("Welcome to the Tomsk State University\n");
	return 0;
}

static void __exit tsulab_exit(void)
{
	proc_remove(proc_file);
	pr_info("Tomsk State University forever!\n");
}

module_init(tsulab_init);
module_exit(tsulab_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("TSU OS Lab Student");
MODULE_DESCRIPTION("Linux kernel module creating /proc/tsulab");
