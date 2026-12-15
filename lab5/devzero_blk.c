#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/atomic.h>
#include <linux/bio.h>
#include <linux/blkdev.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/types.h>
#include <linux/version.h>

#define DEVZERO_DISK_NAME    "devzero"
#define DEVZERO_SECTOR_SIZE  512U
#define DEVZERO_DEFAULT_MB   1024UL

static unsigned long size_mb = DEVZERO_DEFAULT_MB;
module_param(size_mb, ulong, 0444);
MODULE_PARM_DESC(size_mb, "Virtual device capacity in MiB (default: 1024)");

static int devzero_major;
static struct gendisk *devzero_disk;

static atomic64_t devzero_read_bios = ATOMIC64_INIT(0);
static atomic64_t devzero_read_bytes = ATOMIC64_INIT(0);
static atomic64_t devzero_rejected_bios = ATOMIC64_INIT(0);

static void devzero_cleanup_unregistered_disk(struct gendisk *disk)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 18, 0)
	blk_cleanup_disk(disk);
#else
	put_disk(disk);
#endif
}

static void devzero_cleanup_registered_disk(struct gendisk *disk)
{
	del_gendisk(disk);
	devzero_cleanup_unregistered_disk(disk);
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 5, 0)
static int devzero_open(struct gendisk *disk, blk_mode_t mode)
{
	if (mode & BLK_OPEN_WRITE)
		return -EROFS;

	return 0;
}

static void devzero_release(struct gendisk *disk)
{
}
#else
static int devzero_open(struct block_device *bdev, fmode_t mode)
{
	if (mode & FMODE_WRITE)
		return -EROFS;

	return 0;
}

static void devzero_release(struct gendisk *disk, fmode_t mode)
{
}
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
static blk_qc_t devzero_submit_bio(struct bio *bio)
#else
static void devzero_submit_bio(struct bio *bio)
#endif
{
	if (unlikely(bio_op(bio) != REQ_OP_READ)) {
		atomic64_inc(&devzero_rejected_bios);
		bio->bi_status = BLK_STS_NOTSUPP;
		bio_endio(bio);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
		return BLK_QC_T_NONE;
#else
		return;
#endif
	}

	if (likely(bio->bi_iter.bi_size > 0)) {
		atomic64_add(bio->bi_iter.bi_size, &devzero_read_bytes);
		zero_fill_bio(bio);
	}

	atomic64_inc(&devzero_read_bios);
	bio->bi_status = BLK_STS_OK;
	bio_endio(bio);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
	return BLK_QC_T_NONE;
#endif
}

static const struct block_device_operations devzero_fops = {
	.owner      = THIS_MODULE,
	.open       = devzero_open,
	.release    = devzero_release,
	.submit_bio = devzero_submit_bio,
};

static int __init devzero_init(void)
{
	u64 sectors_u64;
	sector_t total_sectors;
	struct gendisk *disk;
	int err;

	if (size_mb == 0) {
		pr_err("size_mb must be >= 1\n");
		return -EINVAL;
	}

	if ((u64)size_mb > (U64_MAX >> (20 - SECTOR_SHIFT))) {
		pr_err("size_mb=%lu overflows sector count\n", size_mb);
		return -EINVAL;
	}

	sectors_u64 = (u64)size_mb << (20 - SECTOR_SHIFT);
	total_sectors = (sector_t)sectors_u64;
	if ((u64)total_sectors != sectors_u64) {
		pr_err("size_mb=%lu exceeds sector_t capacity\n", size_mb);
		return -EINVAL;
	}

	devzero_major = register_blkdev(0, DEVZERO_DISK_NAME);
	if (devzero_major <= 0) {
		pr_err("register_blkdev failed: %d\n", devzero_major);
		return devzero_major < 0 ? devzero_major : -EIO;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 9, 0)
	{
		struct queue_limits lim = {
			.logical_block_size  = DEVZERO_SECTOR_SIZE,
			.physical_block_size = DEVZERO_SECTOR_SIZE,
		};

		disk = blk_alloc_disk(&lim, NUMA_NO_NODE);
	}
#else
	disk = blk_alloc_disk(NUMA_NO_NODE);
#endif
	if (IS_ERR_OR_NULL(disk)) {
		err = IS_ERR(disk) ? PTR_ERR(disk) : -ENOMEM;
		pr_err("blk_alloc_disk failed: %d\n", err);
		goto err_unregister;
	}

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	blk_queue_logical_block_size(disk->queue, DEVZERO_SECTOR_SIZE);
	blk_queue_physical_block_size(disk->queue, DEVZERO_SECTOR_SIZE);
#endif

	disk->major = devzero_major;
	disk->first_minor = 0;
	disk->minors = 1;
	disk->fops = &devzero_fops;
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 16, 0)
	disk->flags |= GENHD_FL_NO_PART_SCAN;
#else
	disk->flags |= GENHD_FL_NO_PART;
#endif
	snprintf(disk->disk_name, DISK_NAME_LEN, "%s", DEVZERO_DISK_NAME);

	set_capacity(disk, total_sectors);
	set_disk_ro(disk, true);

	err = add_disk(disk);
	if (err) {
		pr_err("add_disk failed: %d\n", err);
		devzero_cleanup_unregistered_disk(disk);
		goto err_unregister;
	}

	devzero_disk = disk;
	pr_info("registered /dev/%s (major=%d, capacity=%lu MiB, sectors=%llu, read-only)\n",
		DEVZERO_DISK_NAME, devzero_major, size_mb,
		(unsigned long long)total_sectors);
	return 0;

err_unregister:
	unregister_blkdev(devzero_major, DEVZERO_DISK_NAME);
	devzero_major = 0;
	return err;
}

static void __exit devzero_exit(void)
{
	if (devzero_disk) {
		devzero_cleanup_registered_disk(devzero_disk);
		devzero_disk = NULL;
	}

	if (devzero_major > 0) {
		unregister_blkdev(devzero_major, DEVZERO_DISK_NAME);
		devzero_major = 0;
	}

	pr_info("unloaded (read_bios=%lld, read_bytes=%lld, rejected_bios=%lld)\n",
		(long long)atomic64_read(&devzero_read_bios),
		(long long)atomic64_read(&devzero_read_bytes),
		(long long)atomic64_read(&devzero_rejected_bios));
}

module_init(devzero_init);
module_exit(devzero_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Read-only /dev/zero block device emulator");
MODULE_VERSION("1.0");
