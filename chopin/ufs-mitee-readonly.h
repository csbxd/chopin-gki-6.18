/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Device tree gated MT6893 compatibility for the existing MiTEE supplicant.
 * The read and authenticated write ABI matches the board's rpmb-mtk.c.
 * Key provisioning is forbidden. No contents are logged.
 */
#ifdef __KERNEL__
#include <linux/file.h>
#include <linux/miscdevice.h>
#include <linux/namei.h>
#include <linux/of.h>
#include <linux/rpmb.h>
#include <linux/unaligned.h>
#include <scsi/scsi_common.h>
#endif

#define CHOPIN_RPMB_PROGRAM_KEY	1
#define CHOPIN_RPMB_WRITE	5
#define CHOPIN_RPMB_READ	6
#define CHOPIN_RPMB_COUNTER	7
#define CHOPIN_RPMB_LIMIT	8
#define CHOPIN_RPMB_SET_KEY	9

static DEFINE_MUTEX(chopin_rpmb_lock);
static struct ufs_hba *chopin_host;
static u8 chopin_rpmb_limit;

#ifdef __KERNEL__
/* Public read-only device metadata consumed by the vendor storage service. */
static const struct class chopin_boot_class = { .name = "BOOT" };
static const struct class chopin_geometry_class = { .name = "rpmb_dummy" };
static struct device *chopin_bootdev, *chopin_geometry;
static u32 chopin_type, chopin_mode;

static ssize_t boot_type_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	pr_info_once("chopin: boot type queried\n");
	return sysfs_emit(buf, "%u\n", chopin_type);
}
static DEVICE_ATTR_RO(boot_type);

static ssize_t boot_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", chopin_mode);
}
static DEVICE_ATTR_RO(boot_mode);

static ssize_t reliable_wr_cnt_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	pr_info_once("chopin: UFS transfer limit queried\n");
	return sysfs_emit(buf, "%u\n", READ_ONCE(chopin_rpmb_limit));
}
static DEVICE_ATTR_RO(reliable_wr_cnt);

static struct attribute *chopin_boot_attrs[] = {
	&dev_attr_boot_type.attr,
	&dev_attr_boot_mode.attr,
	NULL
};
static const struct attribute_group chopin_boot_group = {
	.name = "boot",
	.attrs = chopin_boot_attrs,
};
static const struct attribute_group *chopin_boot_groups[] = {
	&chopin_boot_group, NULL
};

static struct attribute *chopin_geometry_attrs[] = {
	&dev_attr_reliable_wr_cnt.attr, NULL
};
ATTRIBUTE_GROUPS(chopin_geometry);

static int chopin_register_metadata(struct device *parent)
{
	const void *tag;
	int len, rc;

	tag = of_get_property(of_chosen, "atag,boot", &len);
	if (!tag || len < 16 || get_unaligned_le32(tag + 4) != 0x41000802)
		return -EINVAL;
	chopin_mode = get_unaligned_le32(tag + 8);
	chopin_type = get_unaligned_le32(tag + 12);
	if (chopin_type != 2)
		return -ENODEV;
	rc = class_register(&chopin_boot_class);
	if (rc)
		return rc;
	rc = class_register(&chopin_geometry_class);
	if (rc)
		goto boot_class;
	chopin_bootdev = device_create_with_groups(&chopin_boot_class, NULL, 0,
			NULL, chopin_boot_groups, "BOOT");
	if (IS_ERR(chopin_bootdev)) {
		rc = PTR_ERR(chopin_bootdev);
		goto geometry_class;
	}
	chopin_geometry = device_create_with_groups(&chopin_geometry_class, parent, 0,
			NULL, chopin_geometry_groups, "rpmb_dummy0");
	if (!IS_ERR(chopin_geometry))
		return 0;
	rc = PTR_ERR(chopin_geometry);
	device_unregister(chopin_bootdev);
geometry_class:
	class_unregister(&chopin_geometry_class);
boot_class:
	class_unregister(&chopin_boot_class);
	return rc;
}

static void chopin_unregister_metadata(void)
{
	device_unregister(chopin_geometry);
	device_unregister(chopin_bootdev);
	class_unregister(&chopin_geometry_class);
	class_unregister(&chopin_boot_class);
}
#endif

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
	struct scsi_sense_hdr sense = {};
	struct scsi_exec_args args = { .sshdr = &sense };
	u8 cmd[12] = { SECURITY_PROTOCOL_OUT, 0xec, 0, 1 };
	int rc, residual = 0, retries = 2;

	/* Only a single read/counter request frame can reach this transport. */
	if (frame->req_resp != cpu_to_be16(RPMB_READ_DATA) &&
	    frame->req_resp != cpu_to_be16(RPMB_GET_WRITE_COUNTER))
		return -EOPNOTSUPP;

	rc = scsi_autopm_get_device(sdev);
	if (rc < 0)
		return rc;
	args.resid = &residual;
	put_unaligned_be32(sizeof(*frame), cmd + 6);
	do {
		memset(&sense, 0, sizeof(sense));
		residual = 0;
		rc = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_OUT, frame, sizeof(*frame),
				      5 * HZ, 0, &args);
		if (rc <= 0 || !scsi_sense_valid(&sense) ||
		    sense.sense_key != UNIT_ATTENTION)
			break;
		pr_info_ratelimited("chopin: UFS unit attention before read\n");
	} while (retries-- > 0);
	if (rc || residual)
		goto done;
	memset(frame, 0, length);
	cmd[0] = SECURITY_PROTOCOL_IN;
	put_unaligned_be32(length, cmd + 6);
	retries = 2;
	do {
		memset(&sense, 0, sizeof(sense));
		residual = 0;
		rc = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_IN, frame, length,
				      5 * HZ, 0, &args);
		if (rc <= 0 || !scsi_sense_valid(&sense) ||
		    sense.sense_key != UNIT_ATTENTION)
			break;
		pr_info_ratelimited("chopin: UFS unit attention on response\n");
	} while (retries-- > 0);
done:
	scsi_autopm_put_device(sdev);
	return rc < 0 ? rc : (rc || residual ? -EIO : 0);
}

static bool chopin_rpmb_size_valid(u32 size)
{
	return size && size <= 24 * 1024 - sizeof(u32) &&
	       !(size % sizeof(struct rpmb_frame));
}

static bool chopin_rpmb_write_only(const struct rpmb_frame *frames, u32 blk_cnt)
{
	u32 i;

	for (i = 0; i < blk_cnt; i++)
		if (frames[i].req_resp != cpu_to_be16(RPMB_WRITE_DATA))
			return false;
	return blk_cnt != 0;
}

static int chopin_rpmb_validate_write(const struct rpmb_frame *frames, u32 size, u8 limit)
{
	u32 blk_cnt;

	if (!limit)
		return -ENODEV;
	if (!frames || !chopin_rpmb_size_valid(size))
		return -EINVAL;
	blk_cnt = size / sizeof(*frames);
	if (blk_cnt > limit)
		return -EINVAL;
	if (!chopin_rpmb_write_only(frames, blk_cnt))
		return -EPERM;
	/* MiTEE supplies the transfer count in the first frame. No padding. */
	if (be16_to_cpu(frames[0].block_count) != blk_cnt)
		return -EINVAL;
	return 0;
}

/* A NULL request selects IN. Retry only this command, never the transaction. */
static int chopin_ufs_write_cmd(struct scsi_device *sdev, const struct rpmb_frame *request,
				struct rpmb_frame *buf, unsigned int length)
{
	u8 cmd[12] = { request ? SECURITY_PROTOCOL_OUT : SECURITY_PROTOCOL_IN, 0xec, 0, 1 };
	blk_opf_t op = request ? REQ_OP_DRV_OUT : REQ_OP_DRV_IN;
	int retries = 2;

	put_unaligned_be32(length, cmd + 6);
	for (;;) {
		struct scsi_sense_hdr sense = {};
		int rc, residual = 0;
		struct scsi_exec_args args = { .sshdr = &sense, .resid = &residual };

		/* scsi_execute_cmd() can clear the residual bytes even on OUT. */
		if (request)
			memcpy(buf, request, length);
		else
			memset(buf, 0, length);
		rc = scsi_execute_cmd(sdev, cmd, op, buf, length, 30 * HZ, 0, &args);
		if (rc < 0)
			return rc;
		if (!rc)
			return residual ? -EIO : 0;
		if (host_byte(rc) || !scsi_status_is_check_condition(rc) ||
		    !scsi_sense_valid(&sense) || sense.sense_key != UNIT_ATTENTION ||
		    !retries--)
			return -EIO;
	}
}

static int chopin_ufs_write(struct scsi_device *sdev, struct rpmb_frame *frames, u32 blk_cnt)
{
	static const struct rpmb_frame result_read = {
		.req_resp = cpu_to_be16(RPMB_RESULT_READ),
	};
	unsigned int length = blk_cnt * sizeof(*frames);
	struct rpmb_frame *resp, *tx;
	int rc = -ENOMEM;

	/* Keep the validated frames intact for retries and MiTEE copyback. */
	tx = kmalloc(length, GFP_KERNEL);
	if (!tx)
		return -ENOMEM;
	resp = kzalloc(sizeof(*resp), GFP_KERNEL);
	if (!resp)
		goto free_tx;

	rc = scsi_autopm_get_device(sdev);
	if (rc < 0)
		goto out;
	if (!chopin_rpmb_write_only(frames, blk_cnt)) {
		rc = -EPERM;
		goto put;
	}
	rc = chopin_ufs_write_cmd(sdev, frames, tx, length);
	if (rc)
		goto put;
	rc = chopin_ufs_write_cmd(sdev, &result_read, resp, sizeof(*resp));
	if (rc)
		goto put;
	rc = chopin_ufs_write_cmd(sdev, NULL, resp, sizeof(*resp));
	/* MiTEE checks the returned write counter in the first frame. */
	if (!rc)
		memcpy(frames, resp, sizeof(*resp));
put:
	scsi_autopm_put_device(sdev);
out:
	kfree_sensitive(resp);
free_tx:
	kfree_sensitive(tx);
	return rc;
}

static long chopin_rpmb_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct rpmb_frame *frames;
	struct scsi_device *sdev;
	void __user *ptr = (void __user *)arg;
	u32 size;
	bool write = cmd == CHOPIN_RPMB_WRITE;
	int rc;

	if (cmd == CHOPIN_RPMB_PROGRAM_KEY || cmd == CHOPIN_RPMB_SET_KEY)
		return -EPERM;
	if (!chopin_is_supplicant()) {
		pr_warn_ratelimited("chopin: RPMB client rejected\n");
		return -EACCES;
	}
	if (!write)
		pr_info_ratelimited("chopin: MiTEE request class=%u\n", cmd);
	if (cmd == CHOPIN_RPMB_LIMIT)
		return put_user((u32)READ_ONCE(chopin_rpmb_limit), (u32 __user *)ptr);
	if (!write && cmd != CHOPIN_RPMB_COUNTER && cmd != CHOPIN_RPMB_READ) {
		pr_notice_ratelimited("chopin: unsupported RPMB request %u\n", cmd);
		return -EOPNOTSUPP;
	}
	if (get_user(size, (u32 __user *)ptr))
		return -EFAULT;
	if (!chopin_rpmb_size_valid(size))
		return -EINVAL;
	if (cmd == CHOPIN_RPMB_COUNTER && size != sizeof(*frames))
		return -EINVAL;

	frames = kzalloc(size, GFP_KERNEL);
	if (!frames)
		return -ENOMEM;
	ptr += sizeof(size);
	rc = -EFAULT;
	if (copy_from_user(frames, ptr, write ? size : sizeof(*frames)))
		goto out;
	if (!write) {
		u16 type = cmd == CHOPIN_RPMB_COUNTER ? RPMB_GET_WRITE_COUNTER : RPMB_READ_DATA;

		rc = -EINVAL;
		if (be16_to_cpu(frames->req_resp) != type)
			goto out;
		if (type == RPMB_READ_DATA)
			frames->block_count = cpu_to_be16(size / sizeof(*frames));
	}

	mutex_lock(&chopin_rpmb_lock);
	if (write) {
		rc = chopin_rpmb_validate_write(frames, size, chopin_rpmb_limit);
		if (rc)
			goto unlock;
	}
	rc = -ENODEV;
	if (chopin_host) {
		sdev = scsi_device_lookup(chopin_host->host, 0, 0,
			ufshcd_upiu_wlun_to_scsi_wlun(UFS_UPIU_RPMB_WLUN));
		if (sdev) {
			if (write)
				rc = chopin_ufs_write(sdev, frames, size / sizeof(*frames));
			else
				rc = chopin_ufs_receive(sdev, frames, size);
			scsi_device_put(sdev);
		}
	}
unlock:
	mutex_unlock(&chopin_rpmb_lock);
	if (!rc && copy_to_user(ptr, frames, size))
		rc = -EFAULT;
out:
	kfree_sensitive(frames);
	if (write)
		pr_info_ratelimited("chopin: MiTEE write transport status=%d\n", rc);
	else
		pr_info_ratelimited("chopin: MiTEE read transport status=%d\n", rc);
	return rc;
}

#ifdef __KERNEL__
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
		chopin_unregister_metadata();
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
		rc = chopin_register_metadata(hba->dev);
		if (rc) {
			dev_warn(hba->dev, "chopin: boot metadata unavailable %d\n", rc);
			mutex_unlock(&chopin_rpmb_lock);
			return;
		}
		rc = misc_register(&chopin_rpmb);
		if (!rc) {
			chopin_host = hba;
			dev_info(hba->dev, "chopin: MiTEE read/write transport ready\n");
		} else {
			chopin_unregister_metadata();
			dev_err(hba->dev, "chopin: RPMB registration error %d\n", rc);
		}
	}
	mutex_unlock(&chopin_rpmb_lock);
}
#endif
