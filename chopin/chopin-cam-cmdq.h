/* SPDX-License-Identifier: GPL-2.0-only */
/* Read-only MT6893 MDP discovery. No raw commands, register access,
 * address lookup, job allocation, execution or synthetic completions.
 */
#ifndef CHOPIN_CAM_CMDQ_H
#define CHOPIN_CAM_CMDQ_H

struct mdp_subsystem {
	u32 prefix;
	s32 id;
	u32 mask;
	char name[30];
};

struct mdp_info {
	s32 event[1023];
	struct mdp_subsystem subsys[44];
	u32 mutex_base;
};

#include "chopin-cmdq-data.h"

#define MDP_GET_CAPS	_IOW('x', 10, int)
#define MDP_GET_DATA	_IOW('x', 11, struct mdp_info)
#define MDP_CAP_WFE	BIT(0)

struct mdp_discovery {
	struct miscdevice misc;
	struct receiver *r;
	u32 opens, users, caps, reads, denied, last;
	u64 requests;
};

static int mdp_info_open(struct inode *inode, struct file *file)
{
	struct mdp_discovery *m = container_of(file->private_data, struct mdp_discovery, misc);

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	guard(mutex)(&m->r->cam->lock);
	if ((!m->r->armed || !m->r->chart) && !capable(CAP_SYS_ADMIN))
		return -EHOSTDOWN;
	if (m->users >= 64)
		return -EMFILE;
	m->users++;
	m->opens++;
	file->private_data = m;
	return 0;
}

static int mdp_info_release(struct inode *inode, struct file *file)
{
	struct mdp_discovery *m = file->private_data;

	guard(mutex)(&m->r->cam->lock);
	m->users--;
	return 0;
}

static long mdp_info_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mdp_discovery *m = file->private_data;
	void __user *data = (void __user *)arg;
	unsigned int nr = _IOC_NR(cmd);

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	if (_IOC_TYPE(cmd) != 'x')
		return -ENOTTY;
	guard(mutex)(&m->r->cam->lock);
	if (nr < 64)
		m->requests |= BIT_ULL(nr);
	switch (cmd) {
	case MDP_GET_CAPS:
		/* This bit describes WFE support on the GCE hardware. */
		if (put_user((u32)MDP_CAP_WFE, (u32 __user *)data))
			return -EFAULT;
		m->caps++;
		return 0;
	case MDP_GET_DATA:
		if (copy_to_user(data, &chopin_gce_data, sizeof(chopin_gce_data)))
			return -EFAULT;
		m->reads++;
		return 0;
	default:
		m->denied++;
		m->last = nr;
		return -ENOTTY;
	}
}

static const struct file_operations mdp_info_ops = {
	.owner = THIS_MODULE, .open = mdp_info_open, .release = mdp_info_release,
	.unlocked_ioctl = mdp_info_ioctl,
};

static int mdp_info_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct mdp_discovery *m;
	int rc;

	BUILD_BUG_ON(sizeof(struct mdp_info) != 6032);
	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->r = r;
	r->discovery = m;
	m->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "mtk_mdp",
		.fops = &mdp_info_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&m->misc);
	if (rc)
		return rc;
	return devm_add_action_or_reset(dev, receiver_drop, &m->misc);
}

static int mdp_info_stats(struct receiver *r, char *buf, int n)
{
	struct mdp_discovery *m = r->discovery;

	if (!m)
		return 0;
	return sysfs_emit_at(buf, n, "mdp_info=%u users=%u caps=%u reads=%u requests=%llx denied=%u last=%u\n",
			     m->opens, m->users, m->caps, m->reads, m->requests, m->denied, m->last);
}
#endif
