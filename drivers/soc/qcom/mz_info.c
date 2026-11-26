// SPDX-License-Identifier: GPL-2.0-only








#include <linux/module.h>
#include <linux/of.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/soc/qcom/smem.h>
#include <linux/meizu_info.h>

#define SMEM_ID_VENDOR0		134
#define STAR_UNIT_INFO_MAGIC	0x77665544U
#define STAR_UNIT_INFO_SIZE	1024

struct star_chosen_info {
	u32 hwrev;
	u32 hwconf;
	u32 swid;
	char prod[20];
	char cpu[32];
	char ram[32];
	bool present;
};

struct star_unit_info {
	u32 magic;
	u32 hwrev;
	u32 hwconf;
	char device[20];
	u32 swid;
	u64 reserved;
	u8 pad[STAR_UNIT_INFO_SIZE - 44];
} __packed;

static struct star_chosen_info star_chosen;
static struct proc_dir_entry *unitinfo_entry;

static char sn[32], chipid[64], psn[32], imei1[32], imei2[32], meid[32];
static char socid[32], sw_version[32], bl_version[32], color[16];
static char ddr_manufacturer[32];
static char model_name[16] = "m2391";
static char project_name[32];
static bool project_is_str;
static u32 bl_unlock, sec, sec_stage, panel_id, rf_id;
static u32 project_id, hw_version, dp_exist, rtx, ssr_flag;
static struct proc_dir_entry *info_dir;

const char *meizu_get_sn(void) { return sn; }
EXPORT_SYMBOL(meizu_get_sn);
const char *meizu_get_chipid(void) { return chipid; }
EXPORT_SYMBOL(meizu_get_chipid);
int bootloader_is_unlock(void) { return bl_unlock == 1 || bl_unlock == 2; }
EXPORT_SYMBOL(bootloader_is_unlock);
int is_secure_chip(void) { return sec == 1; }
EXPORT_SYMBOL(is_secure_chip);
u32 nfc_read_rf_id(void) { return rf_id; }
EXPORT_SYMBOL(nfc_read_rf_id);
bool is_minidump(void) { return dp_exist == 0; }
EXPORT_SYMBOL(is_minidump);
unsigned int cs_get_lcd_id(void) { return panel_id; }
EXPORT_SYMBOL(cs_get_lcd_id);
/* Stock checks only the low byte here, unlike the full-word lcd_id getter. */
bool is_white_lcd(void) { return (u8)panel_id == 1; }
EXPORT_SYMBOL(is_white_lcd);

enum info_entry {
	INFO_DDR, INFO_LCD, INFO_CHIPID, INFO_COLOR, INFO_RTX, INFO_SSR,
	INFO_DP_TYPE, INFO_DP_EXIST, INFO_UNLOCK, INFO_RF, INFO_MP, INFO_PROJECT,
	INFO_HW, INFO_MODEL, INFO_SW, INFO_BL, INFO_SOC, INFO_SOCUID, INFO_MEID,
	INFO_IMEI2, INFO_IMEI1, INFO_SN, INFO_STAGE, INFO_SEC, INFO_PSN,
};
struct info_descriptor { const char *name; enum info_entry entry; };
static const struct info_descriptor entries[] = {
	{ "ddr_manufacturer", INFO_DDR }, { "lcd_id", INFO_LCD },
	{ "chipid", INFO_CHIPID }, { "colortype", INFO_COLOR },
	{ "rtx", INFO_RTX }, { "ssr_flag", INFO_SSR },
	{ "dp_type", INFO_DP_TYPE }, { "dp_exist", INFO_DP_EXIST },
	{ "bl_unlock", INFO_UNLOCK }, { "rf_id", INFO_RF },
	{ "is_mp", INFO_MP }, { "project_id", INFO_PROJECT },
	{ "hw_version", INFO_HW }, { "model_name", INFO_MODEL },
	{ "sw_version", INFO_SW }, { "bl_version", INFO_BL },
	{ "soc_version", INFO_SOC }, { "socuid", INFO_SOCUID },
	{ "meid", INFO_MEID }, { "imei2", INFO_IMEI2 },
	{ "imei1", INFO_IMEI1 }, { "sn", INFO_SN },
	{ "sec_stage", INFO_STAGE }, { "sec", INFO_SEC }, { "psn", INFO_PSN },
};

static int info_show(struct seq_file *seq, void *unused)
{
	const struct info_descriptor *desc = seq->private;
	const char *text = NULL;

	switch (desc->entry) {
	case INFO_DDR: text = ddr_manufacturer; break;
	case INFO_CHIPID: text = chipid; break;
	case INFO_COLOR: text = color; break;
	case INFO_MODEL: text = model_name; break;
	case INFO_SW: text = sw_version; break;
	case INFO_BL: text = bl_version; break;
	case INFO_SOC: text = "SM8550"; break;
	case INFO_MEID: text = meid; break;
	case INFO_IMEI2: text = imei2; break;
	case INFO_IMEI1: text = imei1; break;
	case INFO_SN: text = sn; break;
	case INFO_PSN: text = psn; break;
	case INFO_STAGE:
		text = sec_stage == 1 ? "stage1" : sec_stage == 2 ? "stage2" : "unkonwn";
		break;
	case INFO_SEC: text = sec ? "Secure Chip" : "Non-Secure Chip"; break;
	case INFO_LCD: seq_printf(seq, "0x%06x\n", panel_id); break;
	case INFO_RTX: seq_printf(seq, "%d\n", rtx); break;
	case INFO_SSR: seq_printf(seq, "%d\n", ssr_flag); break;
	case INFO_DP_EXIST: seq_printf(seq, "%d\n", dp_exist); break;
	case INFO_UNLOCK: seq_printf(seq, "%d\n", bl_unlock); break;
	case INFO_RF: seq_printf(seq, "0x%x\n", rf_id); break;
	case INFO_MP: seq_printf(seq, "%d\n", hw_version > 14); break;
	case INFO_PROJECT:
		if (project_is_str)
			text = project_name;
		else
			seq_printf(seq, "0x%02x\n", project_id);
		break;
	case INFO_HW: seq_printf(seq, "0x%x\n", hw_version); break;
	case INFO_DP_TYPE:
		seq_puts(seq, dp_exist == 1 ? "fulldump\n" :
				dp_exist == 0 ? "minidump\n" : "unknown\n");
		break;
	case INFO_SOCUID: seq_printf(seq, "%s%053X\n", socid, 0); break;
	}
	if (text)
		seq_printf(seq, "%s\n", text);
	return 0;
}
static int info_open(struct inode *inode, struct file *file)
{
	return single_open(file, info_show, pde_data(inode));
}
static const struct proc_ops info_ops = {
	.proc_open = info_open, .proc_read = seq_read,
	.proc_lseek = seq_lseek, .proc_release = single_release,
};

static void read_opt_string(struct device_node *node, const char *name,
		char *buffer, size_t size, const char *fallback)
{
	const char *value = NULL;

	if (!node || of_property_read_string(node, name, &value) || !value) {
		if (fallback)
			strscpy(buffer, fallback, size);
		else if (size)
			buffer[0] = '\0';
		return;
	}
	strscpy(buffer, value, size);
}

static int read_opt_u32_or_str(struct device_node *node, const char *name, u32 *out)
{
	const struct property *prop;
	const char *s = NULL;
	int len = 0;

	if (!node)
		return -EINVAL;
	prop = of_find_property(node, name, &len);
	if (!prop)
		return -EINVAL;
	if (len == sizeof(u32))
		return of_property_read_u32(node, name, out);
	if (!of_property_read_string(node, name, &s) && s)
		return kstrtou32(s, 0, out);
	return -EINVAL;
}

static int unitinfo_show(struct seq_file *seq, void *unused)
{
	seq_printf(seq, "Hardware Revision\t: 0x%02X\n", star_chosen.hwrev);
	seq_printf(seq, "Hardware Config\t\t: 0x%02x\n", star_chosen.hwconf);
	seq_printf(seq, "Software Revision\t: 0x%02X\n", star_chosen.swid);
	seq_printf(seq, "Device\t\t\t: %s\n", star_chosen.prod);
	seq_printf(seq, "CPU\t\t\t: %s\n", star_chosen.cpu);
	seq_printf(seq, "RAM\t\t\t: %s\n", star_chosen.ram);
	return 0;
}

static int unitinfo_open(struct inode *inode, struct file *file)
{
	return single_open(file, unitinfo_show, NULL);
}

static const struct proc_ops unitinfo_ops = {
	.proc_open = unitinfo_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void star_unit_smem_init(void)
{
	struct device_node *chosen;
	struct star_unit_info *tmp;
	void *smem_ptr;
	size_t size = 0;
	const char *s = NULL;
	int ret;

	BUILD_BUG_ON(sizeof(struct star_unit_info) != STAR_UNIT_INFO_SIZE);

	chosen = of_find_node_by_path("/chosen");
	if (!chosen)
		return;

	if (of_property_read_string(chosen, "star,prod", &s) || !s || !s[0]) {
		of_node_put(chosen);
		return;
	}

	star_chosen.present = true;
	strscpy(star_chosen.prod, s, sizeof(star_chosen.prod));
	of_property_read_u32(chosen, "star,hwrev", &star_chosen.hwrev);
	of_property_read_u32(chosen, "star,hwconf", &star_chosen.hwconf);
	of_property_read_u32(chosen, "star,swid", &star_chosen.swid);
	read_opt_string(chosen, "star,cpu", star_chosen.cpu, sizeof(star_chosen.cpu), "");
	read_opt_string(chosen, "star,ram", star_chosen.ram, sizeof(star_chosen.ram), "");
	of_node_put(chosen);

	tmp = kzalloc(sizeof(*tmp), GFP_KERNEL);
	if (!tmp) {
		pr_err("mz_info: failed to allocate star_unit_info\n");
		return;
	}

	tmp->magic = STAR_UNIT_INFO_MAGIC;
	tmp->hwrev = star_chosen.hwrev;
	tmp->hwconf = star_chosen.hwconf;
	strscpy(tmp->device, star_chosen.prod, sizeof(tmp->device));
	tmp->swid = star_chosen.swid;

	pr_info("star_unit_info (SMEM) for modem: magic = 0x%08x, device = '%s', hwrev = 0x%x, hwconf = 0x%x, swid = 0x%x\n",
		tmp->magic, tmp->device, tmp->hwrev, tmp->hwconf, tmp->swid);

	ret = qcom_smem_alloc(QCOM_SMEM_HOST_ANY, SMEM_ID_VENDOR0, STAR_UNIT_INFO_SIZE);
	if (ret < 0 && ret != -EEXIST) {
		pr_err("mz_info: failed to allocate SMEM_ID_VENDOR0: %d\n", ret);
		kfree(tmp);
		goto create_unitinfo;
	}

	smem_ptr = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_ID_VENDOR0, &size);
	if (IS_ERR(smem_ptr) || size < sizeof(*tmp)) {
		pr_err("mz_info: failed to get SMEM_ID_VENDOR0 (ptr=%pe, size=%zu)\n",
		       smem_ptr, size);
	} else {
		memcpy(smem_ptr, tmp, sizeof(*tmp));
	}
	kfree(tmp);

create_unitinfo:
	unitinfo_entry = proc_create("unitinfo", 0444, NULL, &unitinfo_ops);
}

static int __init mz_info_init(void)
{
	struct device_node *node = of_find_node_by_path("/bootinfo");
	struct device_node *root = of_find_node_by_path("/");
	const struct property *prop;
	const char *star_model = NULL;
	int len = 0;
	size_t i;

	star_unit_smem_init();

	if (root) {
		if (!of_property_read_string(root, "star,model", &star_model) &&
		    !strcmp(star_model, "mars"))
			strscpy(model_name, "m2392", sizeof(model_name));
		of_node_put(root);
	}

	if (!node) {
		pr_warn("mz_info: /bootinfo node missing, using defaults\n");
		strscpy(bl_version, "unknown", sizeof(bl_version));
		strscpy(ddr_manufacturer, "Unkown", sizeof(ddr_manufacturer));
		strscpy(sw_version, "unknown", sizeof(sw_version));
		goto create_proc;
	}

	read_opt_u32_or_str(node, "sec", &sec);
	read_opt_u32_or_str(node, "sec_stage", &sec_stage);
	read_opt_u32_or_str(node, "rf_id", &rf_id);
	read_opt_u32_or_str(node, "bl_unlock", &bl_unlock);
	read_opt_u32_or_str(node, "dp_exist", &dp_exist);
	read_opt_u32_or_str(node, "lock_flag", &rtx);
	read_opt_u32_or_str(node, "dis_id", &panel_id);
	read_opt_u32_or_str(node, "ssr_flag", &ssr_flag);
	read_opt_u32_or_str(node, "hw_version", &hw_version);

	prop = of_find_property(node, "project_id", &len);
	if (prop && len == sizeof(u32)) {
		of_property_read_u32(node, "project_id", &project_id);
		project_is_str = false;
	} else if (prop) {
		read_opt_string(node, "project_id", project_name, sizeof(project_name), "");
		project_is_str = project_name[0] != '\0';
	}

	prop = of_find_property(node, "sw_version", &len);
	if (prop && len == sizeof(u32)) {
		u32 software = 0;

		if (!of_property_read_u32(node, "sw_version", &software))
			snprintf(sw_version, sizeof(sw_version), "0x%08X", software);
	} else {
		read_opt_string(node, "sw_version", sw_version, sizeof(sw_version), "unknown");
	}

	read_opt_string(node, "psn", psn, sizeof(psn), "");
	read_opt_string(node, "sn", sn, sizeof(sn), "");
	read_opt_string(node, "imei1", imei1, sizeof(imei1), "");
	read_opt_string(node, "imei2", imei2, sizeof(imei2), "");
	read_opt_string(node, "meid", meid, sizeof(meid), "");
	read_opt_string(node, "socid", socid, sizeof(socid), "");
	read_opt_string(node, "color", color, sizeof(color), "");
	read_opt_string(node, "bl_version", bl_version, sizeof(bl_version), "unknown");

	if (of_find_property(node, "ddr_manufacturer", NULL))
		read_opt_string(node, "ddr_manufacturer", ddr_manufacturer,
				sizeof(ddr_manufacturer), "Unkown");
	else
		read_opt_string(node, "ddr_vendor", ddr_manufacturer,
				sizeof(ddr_manufacturer), "Unkown");

	read_opt_string(node, "chipid", chipid, sizeof(chipid), "");
	if (!chipid[0])
		snprintf(chipid, sizeof(chipid), "%s%s%021X", psn, socid, 0);

	of_node_put(node);

create_proc:
	info_dir = proc_mkdir("mz_info", NULL);
	if (!info_dir)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(entries); i++) {
		if (!proc_create_data(entries[i].name, 0444, info_dir, &info_ops,
				(void *)&entries[i])) {
			proc_remove(info_dir);
			return -ENOMEM;
		}
	}
	return 0;
}
static void __exit mz_info_exit(void)
{
	if (unitinfo_entry)
		remove_proc_entry("unitinfo", NULL);
	proc_remove(info_dir);
}
module_init(mz_info_init);
module_exit(mz_info_exit);
MODULE_DESCRIPTION("Meizu device info and SMEM unitinfo driver");
MODULE_LICENSE("GPL");
