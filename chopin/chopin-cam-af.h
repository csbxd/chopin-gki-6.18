/* SPDX-License-Identifier: GPL-2.0-only */
/* K10A main camera DW9800VAF VCM autofocus driver (/dev/MAINAF).
 * Operates strictly on I2C2 @ 0x0c while the main OV64B40 sensor is powered.
 * Performs smooth return-to-center parking before sleep on close/powerdown.
 */
#ifndef CHOPIN_CAM_AF_H
#define CHOPIN_CAM_AF_H

#define AF_MAGIC		'A'
#define AF_MAX_POS		1023U
#define AF_PARK_POS		512U

struct af_motor_info {
	u32 current_pos;
	u32 macro_pos;
	u32 inf_pos;
	u8 is_moving;
	u8 is_open;
	u8 support_sr;
	u8 pad;
};

struct af_motor_name {
	u8 name[32];
};

#define AFIOC_G_MOTORINFO	_IOR(AF_MAGIC, 0, struct af_motor_info)
#define AFIOC_T_MOVETO		_IOW(AF_MAGIC, 1, u32)
#define AFIOC_T_SETINFPOS	_IOW(AF_MAGIC, 2, u32)
#define AFIOC_T_SETMACROPOS	_IOW(AF_MAGIC, 3, u32)
#define AFIOC_S_SETDRVNAME	_IOW(AF_MAGIC, 10, struct af_motor_name)
#define AFIOC_S_SETPOWERDOWN	_IOW(AF_MAGIC, 11, u32)
#define AFIOC_S_SETPOWERCTRL	_IOW(AF_MAGIC, 13, u32)
#define AFIOC_S_SETDRVINIT	_IOW(AF_MAGIC, 16, u32)
#define AFIOC_G_GETDRVNAME	_IOWR(AF_MAGIC, 17, struct af_motor_name)

struct main_af {
	struct miscdevice misc;
	struct receiver *r;
	u32 opens, users, moves, errors, inits, parks;
	u32 curr_pos, inf_pos, macro_pos;
	u8 rail_orig_en, rail_orig_sel;
	int last;
	bool selected, hw_init, rail_on;
};

static bool af_powered(const struct receiver *r)
{
	return r->armed && !r->cam->fault && r->held && !r->held_slot &&
	       r->cam->occupied && r->held->chip && r->held->cal;
}

static int af_rail_set(struct i2c_client *rail, int reg, u8 val, u8 orig_en)
{
	int rc;

	if (reg == WL_SEL(1))
		return -EPERM;
	if (reg == WL_EN && ((val ^ orig_en) & BIT(1)))
		return -EPERM;
	rc = i2c_smbus_write_byte_data(rail, reg, val);
	if (rc)
		return rc;
	rc = i2c_smbus_read_byte_data(rail, reg);
	return rc < 0 ? rc : rc == val ? 0 : -EIO;
}

/* Main camera AF VCM 2.8 V rail is WL2866D2 LDO3 (0x06=128, 0x0e bit 3).
 * Never alter WL2 LDO1 (bit 1), which supplies the active display panel.
 */
static int af_rail_up(struct main_af *af)
{
	struct i2c_client *rail;
	int en, sel, rc;

	if (af->rail_on)
		return 0;
	rail = find_client(af->r->cam, "xiaomi,regulators", 1);
	if (!rail)
		return -ENXIO;
	if (rail->addr != 0x28 || rail->dev.driver) {
		put_device(&rail->dev);
		return -EBUSY;
	}
	en = i2c_smbus_read_byte_data(rail, WL_EN);
	sel = i2c_smbus_read_byte_data(rail, WL_SEL(3));
	if (en < 0 || sel < 0) {
		rc = en < 0 ? en : sel;
		goto out;
	}
	if (en & BIT(3)) {
		rc = -EBUSY;
		goto out;
	}
	af->rail_orig_en = en;
	af->rail_orig_sel = sel;
	rc = af_rail_set(rail, WL_SEL(3), 128, en);
	if (!rc)
		rc = af_rail_set(rail, WL_EN, en | BIT(3), en);
	if (!rc) {
		af->rail_on = true;
		usleep_range(5000, 5500);
	} else {
		af_rail_set(rail, WL_EN, en, en);
		af_rail_set(rail, WL_SEL(3), sel, en);
	}
out:
	put_device(&rail->dev);
	return rc;
}

static int af_rail_down(struct main_af *af)
{
	struct i2c_client *rail;
	int en, rc;

	if (!af->rail_on)
		return 0;
	rail = find_client(af->r->cam, "xiaomi,regulators", 1);
	if (!rail)
		return -ENXIO;
	en = i2c_smbus_read_byte_data(rail, WL_EN);
	if (en < 0) {
		rc = en;
	} else {
		rc = af_rail_set(rail, WL_EN, en & ~BIT(3), en);
		if (!rc)
			rc = af_rail_set(rail, WL_SEL(3), af->rail_orig_sel, en);
	}
	af->rail_on = false;
	put_device(&rail->dev);
	return rc;
}

static int af_i2c_write(struct i2c_client *cl, const u8 *buf, u16 len)
{
	struct i2c_msg msg = { .addr = cl->addr, .len = len, .buf = (u8 *)buf };
	int rc = i2c_transfer(cl->adapter, &msg, 1);

	return rc == 1 ? 0 : rc < 0 ? rc : -EIO;
}

static int af_i2c_read(struct i2c_client *cl, u8 reg, u8 *out)
{
	u8 val = 0;
	struct i2c_msg msgs[2] = {
		{ .addr = cl->addr, .len = 1, .buf = &reg },
		{ .addr = cl->addr, .len = 1, .flags = I2C_M_RD, .buf = &val },
	};
	int rc = i2c_transfer(cl->adapter, msgs, 2);

	if (rc != 2)
		return rc < 0 ? rc : -EIO;
	*out = val;
	return 0;
}

static int af_write_pos(struct i2c_client *cl, u32 pos)
{
	u8 cmd[3] = { 0x03, (u8)((pos >> 8) & 3), (u8)(pos & 0xff) };

	if (pos > AF_MAX_POS)
		return -EINVAL;
	return af_i2c_write(cl, cmd, sizeof(cmd));
}

static int af_init_hw(struct main_af *af, struct i2c_client *cl)
{
	static const u8 sunny[5][2] = {
		{ 0x02, 0x01 }, { 0x02, 0x00 },
		{ 0x02, 0x02 }, { 0x06, 0x80 }, { 0x07, 0x66 },
	};
	static const u8 ofilm[6][2] = {
		{ 0x02, 0x01 }, { 0x02, 0x00 },
		{ 0x02, 0x02 }, { 0x06, 0x80 }, { 0x07, 0x6f }, { 0x10, 0x01 },
	};
	struct attempt req = *af->r->held;
	u8 vendor = 1, hi = 0, lo = 0;
	const u8 (*seq)[2];
	int i, count, rc;

	req.cal_offset = 1;
	req.cal_size = 1;
	req.cal_data = &vendor;
	if (read_calibration(&req))
		vendor = 1;
	seq = vendor == 7 ? ofilm : sunny;
	count = vendor == 7 ? ARRAY_SIZE(ofilm) : ARRAY_SIZE(sunny);
	for (i = 0; i < count; i++) {
		rc = af_i2c_write(cl, seq[i], 2);
		if (rc)
			return rc;
		if (i == 1 || i == count - 1)
			usleep_range(2000, 2500);
	}
	if (!af_i2c_read(cl, 0x03, &hi) && !af_i2c_read(cl, 0x04, &lo))
		af->curr_pos = (((u32)hi << 8) | lo) & AF_MAX_POS;
	else
		af->curr_pos = 0;
	af->hw_init = true;
	af->inits++;
	return 0;
}

static int af_park_hw(struct main_af *af)
{
	struct receiver *r = af->r;
	struct i2c_client *cl;
	u8 sleep_cmd[2] = { 0x02, 0x01 };
	int rc = 0;

	if (!af->hw_init && !af->rail_on)
		return 0;
	if (af->hw_init && af_powered(r)) {
		af->hw_init = false;
		cl = find_client(r->cam, "xiaomi,main-af", 0);
		if (cl) {
			if (cl->addr == 0x0c && !cl->dev.driver) {
				u32 pos = af->curr_pos;

				if (pos > 800) {
					pos = 800;
					rc = af_write_pos(cl, pos);
					usleep_range(3000, 3500);
				}
				while (!rc && pos > AF_PARK_POS + 50) {
					pos -= 50;
					rc = af_write_pos(cl, pos);
					usleep_range(3000, 3500);
				}
				while (!rc && pos + 50 < AF_PARK_POS) {
					pos += 50;
					rc = af_write_pos(cl, pos);
					usleep_range(3000, 3500);
				}
				if (!rc)
					rc = af_write_pos(cl, AF_PARK_POS);
				if (!rc) {
					af->curr_pos = AF_PARK_POS;
					usleep_range(2000, 2500);
					rc = af_i2c_write(cl, sleep_cmd, sizeof(sleep_cmd));
					af->parks++;
				}
			}
			put_device(&cl->dev);
		}
	}
	af->hw_init = false;
	return af_rail_down(af) ?: rc;
}

static int af_move_to(struct main_af *af, u32 pos)
{
	struct receiver *r = af->r;
	struct i2c_client *cl;
	int rc;

	if (pos > AF_MAX_POS || pos < af->inf_pos || pos > af->macro_pos)
		return -EINVAL;
	if (!af_powered(r))
		return -EHOSTDOWN;
	rc = af_rail_up(af);
	if (rc)
		return rc;
	cl = find_client(r->cam, "xiaomi,main-af", 0);
	if (!cl)
		return -ENXIO;
	if (cl->addr != 0x0c || cl->dev.driver) {
		put_device(&cl->dev);
		return -EBUSY;
	}
	if (!af->hw_init) {
		rc = af_init_hw(af, cl);
		if (rc)
			goto out;
	}
	rc = af_write_pos(cl, pos);
	if (!rc) {
		af->curr_pos = pos;
		af->moves++;
	}
out:
	put_device(&cl->dev);
	return rc;
}

static int af_open(struct inode *inode, struct file *file)
{
	struct main_af *af = container_of(file->private_data, struct main_af, misc);
	struct receiver *r = af->r;

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	guard(mutex)(&r->cam->lock);
	if (!r->armed || r->cam->fault)
		return -EHOSTDOWN;
	if (af->users >= 16)
		return -EMFILE;
	af->users++;
	af->opens++;
	file->private_data = af;
	return 0;
}

static int af_release(struct inode *inode, struct file *file)
{
	struct main_af *af = file->private_data;
	struct receiver *r = af->r;

	guard(mutex)(&r->cam->lock);
	if (!--af->users) {
		af_park_hw(af);
		af->selected = false;
	}
	return 0;
}

static long af_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct main_af *af = file->private_data;
	struct receiver *r = af->r;
	void __user *data = (void __user *)arg;
	struct af_motor_name name;
	struct af_motor_info info;
	long rc = 0;

	if (!camera_uid() && !capable(CAP_SYS_ADMIN))
		return -EACCES;
	if (_IOC_TYPE(cmd) != AF_MAGIC)
		return -ENOTTY;
	guard(mutex)(&r->cam->lock);
	if (!r->armed || r->cam->fault)
		return -EHOSTDOWN;
	switch (cmd) {
	case AFIOC_S_SETDRVNAME:
		if (copy_from_user(&name, data, sizeof(name)))
			return -EFAULT;
		name.name[sizeof(name.name) - 1] = '\0';
		if (strcmp((const char *)name.name, "DW9800VAF"))
			return -ENODEV;
		af->selected = true;
		return 1;
	case AFIOC_G_GETDRVNAME:
		if (copy_from_user(&name, data, sizeof(name)))
			return -EFAULT;
		name.name[sizeof(name.name) - 1] = '\0';
		if (strcmp((const char *)name.name, "DW9800VAF"))
			return 0;
		memset(&name, 0, sizeof(name));
		strscpy((char *)name.name, "dw9800vaf", sizeof(name.name));
		if (copy_to_user(data, &name, sizeof(name)))
			return -EFAULT;
		return 1;
	case AFIOC_S_SETDRVINIT:
		return 0;
	case AFIOC_S_SETPOWERCTRL:
		return 0;
	case AFIOC_S_SETPOWERDOWN:
		af_park_hw(af);
		return 1;
	case AFIOC_G_MOTORINFO:
		info = (struct af_motor_info){
			.current_pos = af->curr_pos,
			.macro_pos = af->macro_pos,
			.inf_pos = af->inf_pos,
			.is_moving = 1,
			.is_open = !!af->users,
			.support_sr = 1,
		};
		return copy_to_user(data, &info, sizeof(info)) ? -EFAULT : 0;
	case AFIOC_T_SETINFPOS:
		if (arg > AF_MAX_POS)
			return -EINVAL;
		af->inf_pos = arg;
		return 0;
	case AFIOC_T_SETMACROPOS:
		if (arg > AF_MAX_POS)
			return -EINVAL;
		af->macro_pos = arg;
		return 0;
	case AFIOC_T_MOVETO:
		rc = af_move_to(af, arg);
		break;
	default:
		return -ENOTTY;
	}
	if (rc < 0) {
		af->errors++;
		af->last = rc;
	}
	return rc;
}

static const struct file_operations af_ops = {
	.owner = THIS_MODULE, .open = af_open, .release = af_release,
	.unlocked_ioctl = af_ioctl,
};

static int af_setup(struct receiver *r)
{
	struct device *dev = r->cam->dev;
	struct main_af *af;
	int rc;

	BUILD_BUG_ON(sizeof(struct af_motor_info) != 16);
	BUILD_BUG_ON(sizeof(struct af_motor_name) != 32);
	af = devm_kzalloc(dev, sizeof(*af), GFP_KERNEL);
	if (!af)
		return -ENOMEM;
	af->r = r;
	af->macro_pos = AF_MAX_POS;
	r->af = af;
	af->misc = (struct miscdevice){ .minor = MISC_DYNAMIC_MINOR, .name = "MAINAF",
		.fops = &af_ops, .parent = dev, .mode = 0600 };
	rc = misc_register(&af->misc);
	if (rc)
		return rc;
	return devm_add_action_or_reset(dev, receiver_drop, &af->misc);
}

static int af_stats(struct receiver *r, char *buf, int n)
{
	struct main_af *af = r->af;

	if (!af)
		return 0;
	return sysfs_emit_at(buf, n, "mainaf_opens=%u users=%u moves=%u pos=%u inits=%u parks=%u errors=%u last=%d\n",
			     af->opens, af->users, af->moves, af->curr_pos,
			     af->inits, af->parks, af->errors, af->last);
}
#endif
