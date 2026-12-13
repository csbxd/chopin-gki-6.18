/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Trial-only MT6893 compatibility for the existing MiTEE supplicant.
 * The read protocol matches the board's drivers/char/rpmb/rpmb-mtk.c.
 * No provisioning or storage writes. No contents are logged.
 */
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/namei.h>
#include <linux/of.h>
#include <linux/rpmb.h>
#include <linux/unaligned.h>

#define CHOPIN_RPMB_READ	6
#define CHOPIN_RPMB_COUNTER	7
#define CHOPIN_RPMB_LIMIT	8

static DEFINE_MUTEX(chopin_rpmb_lock);
static struct ufs_hba *chopin_host;
static u8 chopin_rpmb_limit;

static bool chopin_is_supplicant(void)
{
	struct file *exe;
	struct path path;
	bool ok = false;

	if (!uid_eq(current_euid(), GLOBAL_ROOT_UID))
		return false;
	exe = get_task_exe_file(current);
	if (!exe)
		return false;
	if (!kern_path("/vendor/bin/tee-supplicant", LOOKUP_FOLLOW, &path)) {
		ok = path_equal(&exe->f_path, &path);
		path_put(&path);
	}
	fput(exe);
	return ok;
}

static int chopin_ufs_receive(struct scsi_device *sdev, struct rpmb_frame *frame,
			      unsigned int length)
{
	struct scsi_exec_args args = {};
	u8 cmd[12] = { SECURITY_PROTOCOL_OUT, 0xec, 0, 1 };
	int rc, residual = 0;

	/* Only a single read/counter request frame can reach this transport. */
	if (frame->req_resp != cpu_to_be16(RPMB_READ_DATA) &&
	    frame->req_resp != cpu_to_be16(RPMB_GET_WRITE_COUNTER))
		return -EOPNOTSUPP;

	rc = scsi_autopm_get_device(sdev);
	if (rc < 0)
		return rc;
	args.resid = &residual;
	put_unaligned_be32(sizeof(*frame), cmd + 6);
	rc = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_OUT, frame, sizeof(*frame),
			      5 * HZ, 0, &args);
	if (rc || residual)
		goto done;
	memset(frame, 0, length);
	cmd[0] = SECURITY_PROTOCOL_IN;
	put_unaligned_be32(length, cmd + 6);
	rc = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_IN, frame, length,
			      5 * HZ, 0, &args);
done:
	scsi_autopm_put_device(sdev);
	return rc < 0 ? rc : (rc || residual ? -EIO : 0);
}

static long chopin_rpmb_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct rpmb_frame *frames;
	struct scsi_device *sdev;
	void __user *ptr = (void __user *)arg;
	u32 size;
	u16 type;
	int rc;

	if (!chopin_is_supplicant()) {
		pr_warn_ratelimited("chopin: RPMB client rejected\n");
		return -EACCES;
	}
	if (cmd == CHOPIN_RPMB_LIMIT)
		return put_user((u32)READ_ONCE(chopin_rpmb_limit), (u32 __user *)ptr);
	if (cmd != CHOPIN_RPMB_COUNTER && cmd != CHOPIN_RPMB_READ) {
		pr_notice_ratelimited("chopin: unsupported RPMB request %u\n", cmd);
		return -EOPNOTSUPP;
	}
	if (get_user(size, (u32 __user *)ptr))
		return -EFAULT;
	if (!size || size > 24 * 1024 - sizeof(size) || size % sizeof(*frames))
		return -EINVAL;
	if (cmd == CHOPIN_RPMB_COUNTER && size != sizeof(*frames))
		return -EINVAL;

	frames = kzalloc(size, GFP_KERNEL);
	if (!frames)
		return -ENOMEM;
	ptr += sizeof(size);
	rc = -EFAULT;
	if (copy_from_user(frames, ptr, sizeof(*frames)))
		goto out;
	type = cmd == CHOPIN_RPMB_COUNTER ? RPMB_GET_WRITE_COUNTER : RPMB_READ_DATA;
	rc = -EINVAL;
	if (be16_to_cpu(frames->req_resp) != type)
		goto out;
	if (type == RPMB_READ_DATA)
		frames->block_count = cpu_to_be16(size / sizeof(*frames));

	mutex_lock(&chopin_rpmb_lock);
	rc = -ENODEV;
	if (chopin_host) {
		sdev = scsi_device_lookup(chopin_host->host, 0, 0,
			ufshcd_upiu_wlun_to_scsi_wlun(UFS_UPIU_RPMB_WLUN));
		if (sdev) {
			rc = chopin_ufs_receive(sdev, frames, size);
			scsi_device_put(sdev);
		}
	}
	mutex_unlock(&chopin_rpmb_lock);
	if (!rc && copy_to_user(ptr, frames, size))
		rc = -EFAULT;
out:
	kfree_sensitive(frames);
	pr_info_ratelimited("chopin: MiTEE read transport status=%d\n", rc);
	return rc;
}

static const struct file_operations chopin_rpmb_ops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = chopin_rpmb_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static struct miscdevice chopin_rpmb = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "rpmb0",
	.mode = 0600,
	.fops = &chopin_rpmb_ops,
};

static void chopin_rpmb_unregister(struct ufs_hba *hba)
{
	mutex_lock(&chopin_rpmb_lock);
	if (chopin_host == hba) {
		chopin_host = NULL;
		misc_deregister(&chopin_rpmb);
	}
	mutex_unlock(&chopin_rpmb_lock);
}

static void chopin_rpmb_register(struct ufs_hba *hba)
{
	int rc;
	u8 limit = 0;

	if (!of_machine_is_compatible("mediatek,MT6893") ||
	    !of_property_read_bool(hba->dev->of_node, "xiaomi,chopin-mitee-readonly"))
		return;
	rc = ufshcd_read_desc_param(hba, QUERY_DESC_IDN_GEOMETRY, 0,
				     GEOMETRY_DESC_PARAM_RPMB_RW_SIZE, &limit, sizeof(limit));
	if (rc || !limit)
		return;
	mutex_lock(&chopin_rpmb_lock);
	if (!chopin_host) {
		chopin_rpmb.parent = hba->dev;
		WRITE_ONCE(chopin_rpmb_limit, limit);
		rc = misc_register(&chopin_rpmb);
		if (!rc) {
			chopin_host = hba;
			dev_info(hba->dev, "chopin: MiTEE read transport ready\n");
		} else {
			dev_err(hba->dev, "chopin: RPMB registration error %d\n", rc);
		}
	}
	mutex_unlock(&chopin_rpmb_lock);
}
