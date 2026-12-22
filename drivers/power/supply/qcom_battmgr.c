// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022, Linaro Ltd
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include <linux/atomic.h>
#include <linux/auxiliary_bus.h>
#include <linux/devm-helpers.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of_device.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/soc/qcom/battery_charger.h>
#include <linux/soc/qcom/pdr.h>
#include <linux/soc/qcom/pmic_glink.h>
#include <linux/spinlock.h>
#include <linux/math.h>
#include <linux/sysfs.h>
#include <linux/units.h>
#include <linux/workqueue.h>

#define BATTMGR_CHEMISTRY_LEN	4
#define BATTMGR_STRING_LEN	128

enum qcom_battmgr_variant {
	QCOM_BATTMGR_SC8280XP,
	QCOM_BATTMGR_SM8350,
	QCOM_BATTMGR_SM8550,
	QCOM_BATTMGR_X1E80100,
};

#define BATTMGR_BAT_STATUS		0x1

#define BATTMGR_REQUEST_NOTIFICATION	0x4

#define BATTMGR_NOTIFICATION		0x7
#define NOTIF_BAT_PROPERTY		0x30
#define NOTIF_USB_PROPERTY		0x32
#define NOTIF_WLS_PROPERTY		0x34
#define NOTIF_BAT_STATUS		0x80
#define NOTIF_BAT_INFO			0x81
#define NOTIF_BAT_CHARGING_STATE	0x83
#define NOTIF_HBOOST_VMAX_CLAMP		0x79

#define BATTMGR_BAT_INFO		0x9

#define BATTMGR_BAT_DISCHARGE_TIME	0xc

#define BATTMGR_BAT_CHARGE_TIME		0xd

#define BATTMGR_BAT_PROPERTY_GET	0x30
#define BATTMGR_BAT_PROPERTY_SET	0x31
#define BATT_STATUS			0
#define BATT_HEALTH			1
#define BATT_PRESENT			2
#define BATT_CHG_TYPE			3
#define BATT_CAPACITY			4
#define BATT_SOH			5
#define BATT_VOLT_OCV			6
#define BATT_VOLT_NOW			7
#define BATT_VOLT_MAX			8
#define BATT_CURR_NOW			9
#define BATT_CHG_CTRL_LIM		10
#define BATT_CHG_CTRL_LIM_MAX		11
#define BATT_TEMP			12
#define BATT_TECHNOLOGY			13
#define BATT_CHG_COUNTER		14
#define BATT_CYCLE_COUNT		15
#define BATT_CHG_FULL_DESIGN		16
#define BATT_CHG_FULL			17
#define BATT_MODEL_NAME			18
#define BATT_TTF_AVG			19
#define BATT_TTE_AVG			20
#define BATT_RESISTANCE			21
#define BATT_POWER_NOW			22
#define BATT_POWER_AVG			23
#define BATT_CHG_CTRL_EN		24
#define BATT_CHG_CTRL_START_THR		25
#define BATT_CHG_CTRL_END_THR		26

#define BATTMGR_USB_PROPERTY_GET	0x32
#define BATTMGR_USB_PROPERTY_SET	0x33
#define USB_ONLINE			0
#define USB_VOLT_NOW			1
#define USB_VOLT_MAX			2
#define USB_CURR_NOW			3
#define USB_CURR_MAX			4
#define USB_INPUT_CURR_LIMIT		5
#define USB_TYPE			6
#define USB_ADAP_TYPE			7
#define USB_MOISTURE_DET_EN		8
#define USB_MOISTURE_DET_STS		9

#define BATTMGR_WLS_PROPERTY_GET	0x34
#define BATTMGR_WLS_PROPERTY_SET	0x35
#define WLS_ONLINE			0
#define WLS_VOLT_NOW			1
#define WLS_VOLT_MAX			2
#define WLS_CURR_NOW			3
#define WLS_CURR_MAX			4
#define WLS_TYPE			5
#define WLS_BOOST_EN			6

#define BATTMGR_CHG_CTRL_LIMIT_EN	0x48
#define BATTMGR_OEM_PARAM_REQ		0x1000
#define BATTMGR_OEM_EVENT_UNSOL		0x1001
#define BATTMGR_OEM_PARAM_GET_REV_STATE	6
#define BATTMGR_OEM_EVENT_WLS_REV	0
#define CHARGE_CTRL_START_THR_MIN	50
#define CHARGE_CTRL_START_THR_MAX	95
#define CHARGE_CTRL_END_THR_MIN		55
#define CHARGE_CTRL_END_THR_MAX		100
#define CHARGE_CTRL_DELTA_SOC		5

/* QTI ADSP proprietary USB_ADAP_TYPE / USB_TYPE values */
#define QCOM_ADSP_USB_TYPE_APPLE_BRICK	9
#define QCOM_ADSP_USB_TYPE_HVDCP	0x80
#define QCOM_ADSP_USB_TYPE_HVDCP_3	0x81
#define QCOM_ADSP_USB_TYPE_HVDCP_3P5	0x82
#define QCOM_ADSP_USB_TYPE_FLOAT	0x83

#define QCOM_BATTMGR_MAX_WIRED_W	65
#define QCOM_BATTMGR_MAX_WLS_W		50
#define QCOM_BATTMGR_SETTLE_POLLS	8
#define QCOM_BATTMGR_SETTLE_MS		1200
#define QCOM_BATTMGR_MAX_BUS_UV		25000000U
#define QCOM_BATTMGR_MAX_BUS_UA		15000000U
#define QCOM_BATTMGR_MAX_BAT_UV		15000000U
#define QCOM_BATTMGR_MAX_BAT_UA		25000000

struct qcom_battmgr_enable_request {
	struct pmic_glink_hdr hdr;
	__le32 battery_id;
	__le32 power_state;
	__le32 low_capacity;
	__le32 high_capacity;
};

struct qcom_battmgr_property_request {
	struct pmic_glink_hdr hdr;
	__le32 battery;
	__le32 property;
	__le32 value;
};

struct qcom_battmgr_update_request {
	struct pmic_glink_hdr hdr;
	__le32 battery_id;
};

struct qcom_battmgr_charge_time_request {
	struct pmic_glink_hdr hdr;
	__le32 battery_id;
	__le32 percent;
	__le32 reserved;
};

struct qcom_battmgr_discharge_time_request {
	struct pmic_glink_hdr hdr;
	__le32 battery_id;
	__le32 rate; /* 0 for current rate */
	__le32 reserved;
};

struct qcom_battmgr_charge_ctrl_request {
	struct pmic_glink_hdr hdr;
	__le32 enable;
	__le32 target_soc;
	__le32 delta_soc;
};

struct qcom_battmgr_oem_param_request {
	struct pmic_glink_hdr hdr;
	__le32 cmd;
	__le32 reserved;
	__le32 sub_id;
	__le32 param;
	__le32 value;
};

struct qcom_battmgr_message {
	struct pmic_glink_hdr hdr;
	union {
		struct {
			__le32 property;
			__le32 value;
			__le32 result;
		} intval;
		struct {
			__le32 property;
			char model[BATTMGR_STRING_LEN];
		} strval;
		struct {
			/*
			 * 0: mWh
			 * 1: mAh
			 */
			__le32 power_unit;
			__le32 design_capacity;
			__le32 last_full_capacity;
			/*
			 * 0 nonrechargable
			 * 1 rechargable
			 */
			__le32 battery_tech;
			__le32 design_voltage; /* mV */
			__le32 capacity_low;
			__le32 capacity_warning;
			__le32 cycle_count;
			/* thousandth of percent */
			__le32 accuracy;
			__le32 max_sample_time_ms;
			__le32 min_sample_time_ms;
			__le32 max_average_interval_ms;
			__le32 min_average_interval_ms;
			/* granularity between low and warning */
			__le32 capacity_granularity1;
			/* granularity between warning and full */
			__le32 capacity_granularity2;
			/*
			 * 0: no
			 * 1: cold
			 * 2: hot
			 */
			__le32 swappable;
			__le32 capabilities;
			char model_number[BATTMGR_STRING_LEN];
			char serial_number[BATTMGR_STRING_LEN];
			char battery_type[BATTMGR_STRING_LEN];
			char oem_info[BATTMGR_STRING_LEN];
			char battery_chemistry[BATTMGR_CHEMISTRY_LEN];
			char uid[BATTMGR_STRING_LEN];
			__le32 critical_bias;
			u8 day;
			u8 month;
			__le16 year;
			__le32 battery_id;
		} info;
		struct {
			/*
			 * BIT(0) discharging
			 * BIT(1) charging
			 * BIT(2) critical low
			 */
			__le32 battery_state;
			/* mWh or mAh, based on info->power_unit */
			__le32 capacity;
			__le32 rate;
			/* mv */
			__le32 battery_voltage;
			/*
			 * BIT(0) power online
			 * BIT(1) discharging
			 * BIT(2) charging
			 * BIT(3) battery critical
			 */
			__le32 power_state;
			/*
			 * 1: AC
			 * 2: USB
			 * 3: Wireless
			 */
			__le32 charging_source;
			__le32 temperature;
		} status;
		__le32 time;
		__le32 notification;
		struct {
			__le32 field0;
			__le32 value;
			__le32 field2;
			__le32 field3;
			__le32 field4;
		} oem_param;
		struct {
			__le32 event_type;
			u8 status;
			u8 sub[3];
			u8 data[4];
			u8 sub_len;
			u8 pad[3];
		} oem_unsol;
	};
};

#define BATTMGR_CHARGING_SOURCE_AC	1
#define BATTMGR_CHARGING_SOURCE_USB	2
#define BATTMGR_CHARGING_SOURCE_WIRELESS 3

enum qcom_battmgr_unit {
	QCOM_BATTMGR_UNIT_mWh = 0,
	QCOM_BATTMGR_UNIT_mAh = 1
};

struct qcom_battmgr_info {
	bool valid;

	bool present;
	unsigned int charge_type;
	unsigned int design_capacity;
	unsigned int last_full_capacity;
	unsigned int voltage_max_design;
	unsigned int voltage_max;
	unsigned int capacity_low;
	unsigned int capacity_warning;
	unsigned int cycle_count;
	unsigned int charge_count;
	bool charge_ctrl_enable;
	unsigned int charge_ctrl_start;
	unsigned int charge_ctrl_end;
	char model_number[BATTMGR_STRING_LEN];
	char serial_number[BATTMGR_STRING_LEN];
	char oem_info[BATTMGR_STRING_LEN];
	unsigned char technology;
	unsigned char day;
	unsigned char month;
	unsigned short year;
};

struct qcom_battmgr_status {
	unsigned int status;
	unsigned int health;
	unsigned int capacity;
	unsigned int raw_capacity;
	unsigned int percent;
	int current_now;
	int power_now;
	unsigned int voltage_now;
	unsigned int voltage_ocv;
	unsigned int temperature;
	unsigned int resistance;
	unsigned int soh_percent;

	unsigned int discharge_time;
	unsigned int charge_time;
};

struct qcom_battmgr_ac {
	bool online;
};

struct qcom_battmgr_usb {
	bool online;
	unsigned int voltage_now;
	unsigned int voltage_max;
	int current_now;
	unsigned int current_max;
	unsigned int current_limit;
	unsigned int usb_type;
	unsigned int adap_type;
	unsigned int moisture_det_en;
	unsigned int moisture_det_sts;
};

struct qcom_battmgr_wireless {
	bool online;
	bool reverse_chg_en;
	u32 reverse_chg_stat;
	u32 oem_param_val;
	unsigned int voltage_now;
	unsigned int voltage_max;
	int current_now;
	unsigned int current_max;
};

struct qcom_battmgr {
	struct device *dev;
	struct pmic_glink_client *client;

	enum qcom_battmgr_variant variant;

	struct power_supply *ac_psy;
	struct power_supply *bat_psy;
	struct power_supply *usb_psy;
	struct power_supply *wls_psy;
	struct power_supply_desc usb_psy_desc;

	enum qcom_battmgr_unit unit;

	spinlock_t resp_lock;
	u32 expected_opcode;
	u32 expected_property;
	int error;
	struct completion ack;

	bool service_up;

	struct qcom_battmgr_info info;
	struct qcom_battmgr_status status;
	struct qcom_battmgr_ac ac;
	struct qcom_battmgr_usb usb;
	struct qcom_battmgr_wireless wireless;

	struct workqueue_struct *wq;
	struct work_struct enable_work;
	struct delayed_work state_work;
	struct work_struct hboost_work;
	atomic_t hboost_vmax_mv;

	int pending_usb_icl;
	bool has_pending_usb_icl;
	unsigned int settle_polls;
	bool was_online;

	int quick_charge_type;
	int power_max_w;
	int peak_power_w;
	int pd_verified;
	int soc_decimal;
	int soc_decimal_rate;
	int tx_adapter;
	int wls_signal_strength;

	/*
	 * @lock is used to prevent concurrent power supply requests to the
	 * firmware, as it then stops responding.
	 */
	struct mutex lock;
};

static int qcom_battmgr_request(struct qcom_battmgr *battmgr, void *data, size_t len)
{
	const struct pmic_glink_hdr *hdr = data;
	u32 opcode = le32_to_cpu(hdr->opcode);
	u32 property = U32_MAX;
	unsigned long flags;
	unsigned long left;
	int ret;

	if (!READ_ONCE(battmgr->service_up))
		return -EAGAIN;

	if (opcode >= BATTMGR_BAT_PROPERTY_GET && opcode <= BATTMGR_WLS_PROPERTY_SET &&
	    len >= sizeof(struct qcom_battmgr_property_request))
		property = le32_to_cpu(((const struct qcom_battmgr_property_request *)data)->property);

	spin_lock_irqsave(&battmgr->resp_lock, flags);
	battmgr->expected_opcode = opcode;
	battmgr->expected_property = property;
	battmgr->error = 0;
	reinit_completion(&battmgr->ack);
	spin_unlock_irqrestore(&battmgr->resp_lock, flags);

	ret = pmic_glink_send(battmgr->client, data, len);
	if (ret < 0)
		goto out_clear;

	left = wait_for_completion_timeout(&battmgr->ack, HZ);
	if (!left) {
		ret = -ETIMEDOUT;
		goto out_clear;
	}

	ret = battmgr->error;
	if (ret > 0)
		ret = -ENODATA;

out_clear:
	spin_lock_irqsave(&battmgr->resp_lock, flags);
	battmgr->expected_opcode = 0;
	battmgr->expected_property = U32_MAX;
	spin_unlock_irqrestore(&battmgr->resp_lock, flags);

	return ret;
}

static int qcom_battmgr_request_property(struct qcom_battmgr *battmgr, int opcode,
					 int property, u32 value)
{
	struct qcom_battmgr_property_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(opcode),
		.battery = cpu_to_le32(0),
		.property = cpu_to_le32(property),
		.value = cpu_to_le32(value),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static int qcom_battmgr_update_status(struct qcom_battmgr *battmgr)
{
	struct qcom_battmgr_update_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_BAT_STATUS),
		.battery_id = cpu_to_le32(0),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static int qcom_battmgr_update_info(struct qcom_battmgr *battmgr)
{
	struct qcom_battmgr_update_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_BAT_INFO),
		.battery_id = cpu_to_le32(0),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static int qcom_battmgr_update_charge_time(struct qcom_battmgr *battmgr)
{
	struct qcom_battmgr_charge_time_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_BAT_CHARGE_TIME),
		.battery_id = cpu_to_le32(0),
		.percent = cpu_to_le32(100),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static int qcom_battmgr_update_discharge_time(struct qcom_battmgr *battmgr)
{
	struct qcom_battmgr_discharge_time_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_BAT_DISCHARGE_TIME),
		.battery_id = cpu_to_le32(0),
		.rate = cpu_to_le32(0),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static const u8 sm8350_bat_prop_map[] = {
	[POWER_SUPPLY_PROP_STATUS] = BATT_STATUS,
	[POWER_SUPPLY_PROP_HEALTH] = BATT_HEALTH,
	[POWER_SUPPLY_PROP_PRESENT] = BATT_PRESENT,
	[POWER_SUPPLY_PROP_CHARGE_TYPE] = BATT_CHG_TYPE,
	[POWER_SUPPLY_PROP_CAPACITY] = BATT_CAPACITY,
	[POWER_SUPPLY_PROP_VOLTAGE_OCV] = BATT_VOLT_OCV,
	[POWER_SUPPLY_PROP_VOLTAGE_NOW] = BATT_VOLT_NOW,
	[POWER_SUPPLY_PROP_VOLTAGE_MAX] = BATT_VOLT_MAX,
	[POWER_SUPPLY_PROP_CURRENT_NOW] = BATT_CURR_NOW,
	[POWER_SUPPLY_PROP_TEMP] = BATT_TEMP,
	[POWER_SUPPLY_PROP_TECHNOLOGY] = BATT_TECHNOLOGY,
	[POWER_SUPPLY_PROP_CHARGE_COUNTER] =  BATT_CHG_COUNTER,
	[POWER_SUPPLY_PROP_CYCLE_COUNT] = BATT_CYCLE_COUNT,
	[POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN] =  BATT_CHG_FULL_DESIGN,
	[POWER_SUPPLY_PROP_CHARGE_FULL] = BATT_CHG_FULL,
	[POWER_SUPPLY_PROP_MODEL_NAME] = BATT_MODEL_NAME,
	[POWER_SUPPLY_PROP_TIME_TO_FULL_AVG] = BATT_TTF_AVG,
	[POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG] = BATT_TTE_AVG,
	[POWER_SUPPLY_PROP_INTERNAL_RESISTANCE] = BATT_RESISTANCE,
	[POWER_SUPPLY_PROP_STATE_OF_HEALTH] = BATT_SOH,
	[POWER_SUPPLY_PROP_POWER_NOW] = BATT_POWER_NOW,
	[POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD] = BATT_CHG_CTRL_START_THR,
	[POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD] = BATT_CHG_CTRL_END_THR,
};

static int qcom_battmgr_bat_sm8350_update(struct qcom_battmgr *battmgr,
					  enum power_supply_property psp)
{
	unsigned int prop;
	int ret;

	if (psp >= ARRAY_SIZE(sm8350_bat_prop_map))
		return -EINVAL;

	prop = sm8350_bat_prop_map[psp];

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_BAT_PROPERTY_GET, prop, 0);
	mutex_unlock(&battmgr->lock);

	return ret;
}

static int qcom_battmgr_bat_sc8280xp_update(struct qcom_battmgr *battmgr,
					    enum power_supply_property psp)
{
	int ret;

	mutex_lock(&battmgr->lock);

	if (!battmgr->info.valid) {
		ret = qcom_battmgr_update_info(battmgr);
		if (ret < 0)
			goto out_unlock;
		battmgr->info.valid = true;
	}

	ret = qcom_battmgr_update_status(battmgr);
	if (ret < 0)
		goto out_unlock;

	if (psp == POWER_SUPPLY_PROP_TIME_TO_FULL_AVG) {
		ret = qcom_battmgr_update_charge_time(battmgr);
		if (ret < 0) {
			ret = -ENODATA;
			goto out_unlock;
		}
	}

	if (psp == POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG) {
		ret = qcom_battmgr_update_discharge_time(battmgr);
		if (ret < 0) {
			ret = -ENODATA;
			goto out_unlock;
		}
	}

out_unlock:
	mutex_unlock(&battmgr->lock);
	return ret;
}

static int qcom_battmgr_bat_get_property(struct power_supply *psy,
					 enum power_supply_property psp,
					 union power_supply_propval *val)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);
	enum qcom_battmgr_unit unit = battmgr->unit;
	int ret;

	if (!battmgr->service_up)
		return -EAGAIN;

	if (battmgr->variant == QCOM_BATTMGR_SC8280XP ||
	    battmgr->variant == QCOM_BATTMGR_X1E80100)
		ret = qcom_battmgr_bat_sc8280xp_update(battmgr, psp);
	else
		ret = qcom_battmgr_bat_sm8350_update(battmgr, psp);
	if (ret < 0)
		return ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = battmgr->status.status;
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		val->intval = battmgr->info.charge_type;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = battmgr->status.health;
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = battmgr->info.present;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = battmgr->info.technology;
		break;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		val->intval = battmgr->info.cycle_count;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = battmgr->info.voltage_max_design;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = battmgr->info.voltage_max;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = battmgr->status.voltage_now;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		val->intval = battmgr->status.voltage_ocv;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = battmgr->status.current_now;
		break;
	case POWER_SUPPLY_PROP_POWER_NOW:
		val->intval = battmgr->status.power_now;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		if (unit != QCOM_BATTMGR_UNIT_mAh)
			return -ENODATA;
		val->intval = battmgr->info.design_capacity;
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		if (unit != QCOM_BATTMGR_UNIT_mAh)
			return -ENODATA;
		val->intval = battmgr->info.last_full_capacity;
		break;
	case POWER_SUPPLY_PROP_CHARGE_EMPTY:
		if (unit != QCOM_BATTMGR_UNIT_mAh)
			return -ENODATA;
		val->intval = battmgr->info.capacity_low;
		break;
	case POWER_SUPPLY_PROP_CHARGE_NOW:
		if (unit != QCOM_BATTMGR_UNIT_mAh)
			return -ENODATA;
		val->intval = battmgr->status.capacity;
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		val->intval = battmgr->info.charge_count;
		break;
	case POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN:
		if (unit != QCOM_BATTMGR_UNIT_mWh)
			return -ENODATA;
		val->intval = battmgr->info.design_capacity;
		break;
	case POWER_SUPPLY_PROP_ENERGY_FULL:
		if (unit != QCOM_BATTMGR_UNIT_mWh)
			return -ENODATA;
		val->intval = battmgr->info.last_full_capacity;
		break;
	case POWER_SUPPLY_PROP_ENERGY_EMPTY:
		if (unit != QCOM_BATTMGR_UNIT_mWh)
			return -ENODATA;
		val->intval = battmgr->info.capacity_low;
		break;
	case POWER_SUPPLY_PROP_ENERGY_NOW:
		if (unit != QCOM_BATTMGR_UNIT_mWh)
			return -ENODATA;
		val->intval = battmgr->status.capacity;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		if (battmgr->status.percent == (unsigned int)-1)
			return -ENODATA;
		val->intval = battmgr->status.percent;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = battmgr->status.temperature;
		break;
	case POWER_SUPPLY_PROP_INTERNAL_RESISTANCE:
		val->intval = battmgr->status.resistance;
		break;
	case POWER_SUPPLY_PROP_STATE_OF_HEALTH:
		val->intval = battmgr->status.soh_percent;
		break;
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG:
		val->intval = battmgr->status.discharge_time;
		break;
	case POWER_SUPPLY_PROP_TIME_TO_FULL_AVG:
		val->intval = battmgr->status.charge_time;
		break;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD:
		val->intval = battmgr->info.charge_ctrl_start;
		break;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD:
		val->intval = battmgr->info.charge_ctrl_end;
		break;
	case POWER_SUPPLY_PROP_MANUFACTURE_YEAR:
		val->intval = battmgr->info.year;
		break;
	case POWER_SUPPLY_PROP_MANUFACTURE_MONTH:
		val->intval = battmgr->info.month;
		break;
	case POWER_SUPPLY_PROP_MANUFACTURE_DAY:
		val->intval = battmgr->info.day;
		break;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = battmgr->info.model_number;
		break;
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = battmgr->info.oem_info;
		break;
	case POWER_SUPPLY_PROP_SERIAL_NUMBER:
		val->strval = battmgr->info.serial_number;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int qcom_battmgr_set_charge_control(struct qcom_battmgr *battmgr,
					   bool enable, u32 target_soc, u32 delta_soc)
{
	struct qcom_battmgr_charge_ctrl_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_CHG_CTRL_LIMIT_EN),
		.enable = cpu_to_le32(enable),
		.target_soc = cpu_to_le32(target_soc),
		.delta_soc = cpu_to_le32(delta_soc),
	};

	return qcom_battmgr_request(battmgr, &request, sizeof(request));
}

static int qcom_battmgr_set_charge_start_threshold(struct qcom_battmgr *battmgr, int start_soc)
{
	u32 target_soc, delta_soc;
	int ret;
	bool enable = start_soc != 0;

	start_soc = clamp(start_soc, CHARGE_CTRL_START_THR_MIN, CHARGE_CTRL_START_THR_MAX);

	/*
	 * If the new start threshold is larger than the old end threshold,
	 * move the end threshold one step (DELTA_SOC) after the new start
	 * threshold.
	 */
	if (start_soc > battmgr->info.charge_ctrl_end) {
		target_soc = start_soc + CHARGE_CTRL_DELTA_SOC;
		target_soc = min_t(u32, target_soc, CHARGE_CTRL_END_THR_MAX);
		delta_soc = target_soc - start_soc;
		delta_soc = min_t(u32, delta_soc, CHARGE_CTRL_DELTA_SOC);
	} else {
		target_soc =  battmgr->info.charge_ctrl_end;
		delta_soc = battmgr->info.charge_ctrl_end - start_soc;
	}

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_set_charge_control(battmgr, enable, target_soc, delta_soc);
	mutex_unlock(&battmgr->lock);
	if (!ret) {
		battmgr->info.charge_ctrl_enable = enable;
		battmgr->info.charge_ctrl_start = start_soc;
		battmgr->info.charge_ctrl_end = target_soc;
	}

	return 0;
}

static int qcom_battmgr_set_charge_end_threshold(struct qcom_battmgr *battmgr, int end_soc)
{
	u32 delta_soc = CHARGE_CTRL_DELTA_SOC;
	int ret;
	bool enable = battmgr->info.charge_ctrl_enable;

	end_soc = clamp(end_soc, CHARGE_CTRL_END_THR_MIN, CHARGE_CTRL_END_THR_MAX);

	if (battmgr->info.charge_ctrl_start && end_soc > battmgr->info.charge_ctrl_start)
		delta_soc = end_soc - battmgr->info.charge_ctrl_start;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_set_charge_control(battmgr, enable, end_soc, delta_soc);
	mutex_unlock(&battmgr->lock);
	if (!ret) {
		battmgr->info.charge_ctrl_start = end_soc - delta_soc;
		battmgr->info.charge_ctrl_end = end_soc;
	}

	return 0;
}

static int qcom_battmgr_charge_control_thresholds_init(struct qcom_battmgr *battmgr)
{
	int ret;
	u8 en, end_soc, start_soc, delta_soc;

	ret = nvmem_cell_read_u8(battmgr->dev->parent, "charge_limit_en", &en);
	if (!ret && en != 0) {
		ret = nvmem_cell_read_u8(battmgr->dev->parent, "charge_limit_end", &end_soc);
		if (ret < 0)
			return ret;

		ret = nvmem_cell_read_u8(battmgr->dev->parent, "charge_limit_delta", &delta_soc);
		if (ret < 0)
			return ret;

		if (delta_soc >= end_soc)
			return -EINVAL;

		start_soc = end_soc - delta_soc;
		end_soc = clamp(end_soc, CHARGE_CTRL_END_THR_MIN, CHARGE_CTRL_END_THR_MAX);
		start_soc = clamp(start_soc, CHARGE_CTRL_START_THR_MIN, CHARGE_CTRL_START_THR_MAX);

		battmgr->info.charge_ctrl_start = start_soc;
		battmgr->info.charge_ctrl_end = end_soc;
	}

	return 0;
}

static int qcom_battmgr_bat_is_writeable(struct power_supply *psy,
					 enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD:
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD:
		return 1;
	default:
		return 0;
	}

	return 0;
}

static int qcom_battmgr_bat_set_property(struct power_supply *psy,
					 enum power_supply_property psp,
					 const union power_supply_propval *pval)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);

	if (!battmgr->service_up)
		return -EAGAIN;

	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD:
		return qcom_battmgr_set_charge_start_threshold(battmgr, pval->intval);
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD:
		return qcom_battmgr_set_charge_end_threshold(battmgr, pval->intval);
	default:
		return -EINVAL;
	}

	return 0;
}

static const enum power_supply_property sc8280xp_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_EMPTY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_ENERGY_FULL,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_MANUFACTURE_YEAR,
	POWER_SUPPLY_PROP_MANUFACTURE_MONTH,
	POWER_SUPPLY_PROP_MANUFACTURE_DAY,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
};

static const struct power_supply_desc sc8280xp_bat_psy_desc = {
	.name = "qcom-battmgr-bat",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = sc8280xp_bat_props,
	.num_properties = ARRAY_SIZE(sc8280xp_bat_props),
	.get_property = qcom_battmgr_bat_get_property,
};

static const enum power_supply_property x1e80100_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_EMPTY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_ENERGY_FULL,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_MANUFACTURE_YEAR,
	POWER_SUPPLY_PROP_MANUFACTURE_MONTH,
	POWER_SUPPLY_PROP_MANUFACTURE_DAY,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD,
};

static const struct power_supply_desc x1e80100_bat_psy_desc = {
	.name = "qcom-battmgr-bat",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = x1e80100_bat_props,
	.num_properties = ARRAY_SIZE(x1e80100_bat_props),
	.get_property = qcom_battmgr_bat_get_property,
	.set_property = qcom_battmgr_bat_set_property,
	.property_is_writeable = qcom_battmgr_bat_is_writeable,
};

static const enum power_supply_property sm8350_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_TIME_TO_FULL_AVG,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_STATE_OF_HEALTH,
	POWER_SUPPLY_PROP_POWER_NOW,
};

static const struct power_supply_desc sm8350_bat_psy_desc = {
	.name = "qcom-battmgr-bat",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = sm8350_bat_props,
	.num_properties = ARRAY_SIZE(sm8350_bat_props),
	.get_property = qcom_battmgr_bat_get_property,
};

static const enum power_supply_property sm8550_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_TIME_TO_FULL_AVG,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_STATE_OF_HEALTH,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD,
};

static const struct power_supply_desc sm8550_bat_psy_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = sm8550_bat_props,
	.num_properties = ARRAY_SIZE(sm8550_bat_props),
	.get_property = qcom_battmgr_bat_get_property,
	.set_property = qcom_battmgr_bat_set_property,
	.property_is_writeable = qcom_battmgr_bat_is_writeable,
};

static int qcom_battmgr_ac_get_property(struct power_supply *psy,
					enum power_supply_property psp,
					union power_supply_propval *val)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);
	int ret;

	if (!battmgr->service_up)
		return -EAGAIN;

	ret = qcom_battmgr_bat_sc8280xp_update(battmgr, psp);
	if (ret)
		return ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = battmgr->ac.online;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static const enum power_supply_property sc8280xp_ac_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static const struct power_supply_desc sc8280xp_ac_psy_desc = {
	.name = "qcom-battmgr-ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = sc8280xp_ac_props,
	.num_properties = ARRAY_SIZE(sc8280xp_ac_props),
	.get_property = qcom_battmgr_ac_get_property,
};

static const u8 sm8350_usb_prop_map[] = {
	[POWER_SUPPLY_PROP_ONLINE] = USB_ONLINE,
	[POWER_SUPPLY_PROP_VOLTAGE_NOW] = USB_VOLT_NOW,
	[POWER_SUPPLY_PROP_VOLTAGE_MAX] = USB_VOLT_MAX,
	[POWER_SUPPLY_PROP_CURRENT_NOW] = USB_CURR_NOW,
	[POWER_SUPPLY_PROP_CURRENT_MAX] = USB_CURR_MAX,
	[POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT] = USB_INPUT_CURR_LIMIT,
	[POWER_SUPPLY_PROP_USB_TYPE] = USB_TYPE,
};

static int qcom_battmgr_usb_sm8350_update(struct qcom_battmgr *battmgr,
					  enum power_supply_property psp)
{
	unsigned int prop;
	int ret;

	if (psp >= ARRAY_SIZE(sm8350_usb_prop_map))
		return -EINVAL;

	prop = sm8350_usb_prop_map[psp];

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, prop, 0);
	if (!ret && psp == POWER_SUPPLY_PROP_USB_TYPE) {
		qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
					      USB_ONLINE, 0);
		qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
					      USB_ADAP_TYPE, 0);
	}
	mutex_unlock(&battmgr->lock);

	return ret;
}

static unsigned int qcom_battmgr_sanitize_usb_type(unsigned int raw);
static unsigned int qcom_battmgr_effective_usb_type(const struct qcom_battmgr *battmgr);

static int qcom_battmgr_usb_get_property(struct power_supply *psy,
					 enum power_supply_property psp,
					 union power_supply_propval *val)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);
	int ret;

	if (!battmgr->service_up)
		return -EAGAIN;

	if (battmgr->variant == QCOM_BATTMGR_SC8280XP ||
	    battmgr->variant == QCOM_BATTMGR_X1E80100)
		ret = qcom_battmgr_bat_sc8280xp_update(battmgr, psp);
	else
		ret = qcom_battmgr_usb_sm8350_update(battmgr, psp);
	if (ret)
		return ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = battmgr->usb.online;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = battmgr->usb.voltage_now;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = battmgr->usb.voltage_max;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = battmgr->usb.current_now;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = battmgr->usb.current_max;
		break;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		val->intval = battmgr->usb.current_limit;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = battmgr->usb.online ?
			      qcom_battmgr_sanitize_usb_type(
				      qcom_battmgr_effective_usb_type(battmgr)) :
			      POWER_SUPPLY_USB_TYPE_UNKNOWN;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static const enum power_supply_property sc8280xp_usb_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static const struct power_supply_desc sc8280xp_usb_psy_desc = {
	.name = "qcom-battmgr-usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = sc8280xp_usb_props,
	.num_properties = ARRAY_SIZE(sc8280xp_usb_props),
	.get_property = qcom_battmgr_usb_get_property,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_ACA)     |
		     BIT(POWER_SUPPLY_USB_TYPE_C)       |
		     BIT(POWER_SUPPLY_USB_TYPE_PD)      |
		     BIT(POWER_SUPPLY_USB_TYPE_PD_DRP)  |
		     BIT(POWER_SUPPLY_USB_TYPE_PD_PPS)  |
		     BIT(POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID),
};

static const enum power_supply_property sm8350_usb_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static unsigned int qcom_battmgr_sanitize_usb_type(unsigned int raw)
{
	switch (raw) {
	case POWER_SUPPLY_USB_TYPE_UNKNOWN:
	case POWER_SUPPLY_USB_TYPE_SDP:
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_CDP:
	case POWER_SUPPLY_USB_TYPE_ACA:
	case POWER_SUPPLY_USB_TYPE_C:
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_DRP:
	case POWER_SUPPLY_USB_TYPE_PD_PPS:
		return raw;
	case QCOM_ADSP_USB_TYPE_APPLE_BRICK:
		return POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID;
	case QCOM_ADSP_USB_TYPE_HVDCP:
	case QCOM_ADSP_USB_TYPE_HVDCP_3:
	case QCOM_ADSP_USB_TYPE_HVDCP_3P5:
		return POWER_SUPPLY_USB_TYPE_DCP;
	case QCOM_ADSP_USB_TYPE_FLOAT:
		return POWER_SUPPLY_USB_TYPE_SDP;
	default:
		return POWER_SUPPLY_USB_TYPE_UNKNOWN;
	}
}

static enum power_supply_type qcom_battmgr_adap_to_psy_type(unsigned int adap)
{
	switch (adap) {
	case POWER_SUPPLY_USB_TYPE_SDP:
	case QCOM_ADSP_USB_TYPE_FLOAT:
		return POWER_SUPPLY_TYPE_USB;
	case POWER_SUPPLY_USB_TYPE_CDP:
		return POWER_SUPPLY_TYPE_USB_CDP;
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_ACA:
	case QCOM_ADSP_USB_TYPE_APPLE_BRICK:
	case POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID:
	case QCOM_ADSP_USB_TYPE_HVDCP:
	case QCOM_ADSP_USB_TYPE_HVDCP_3:
	case QCOM_ADSP_USB_TYPE_HVDCP_3P5:
		return POWER_SUPPLY_TYPE_USB_DCP;
	case POWER_SUPPLY_USB_TYPE_C:
		return POWER_SUPPLY_TYPE_USB_TYPE_C;
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_PPS:
		return POWER_SUPPLY_TYPE_USB_PD;
	case POWER_SUPPLY_USB_TYPE_PD_DRP:
		return POWER_SUPPLY_TYPE_USB_PD_DRP;
	default:
		return POWER_SUPPLY_TYPE_USB;
	}
}

static unsigned int qcom_battmgr_effective_usb_type(const struct qcom_battmgr *battmgr)
{
	unsigned int adap = battmgr->usb.adap_type;
	unsigned int usb_type = battmgr->usb.usb_type;

	/*
	 * On m2392 ADSP, a PC USB-C data port commonly reports USB_ADAP_TYPE=C (5)
	 * while BC1.2 USB_TYPE is SDP (1) or CDP (3). Prefer SDP/CDP so healthd
	 * classifies it as USB (not AC), HyperOS treats it as standard USB, and
	 * USB gadget vbus_draw ICL updates are applied cleanly.
	 */
	if (adap == POWER_SUPPLY_USB_TYPE_C &&
	    (usb_type == POWER_SUPPLY_USB_TYPE_SDP ||
	     usb_type == POWER_SUPPLY_USB_TYPE_CDP))
		return usb_type;

	return adap ? adap : usb_type;
}

static const char *qcom_battmgr_adap_to_real_type(const struct qcom_battmgr *battmgr)
{
	unsigned int adap;

	if (!battmgr->usb.online)
		return "Unknown";

	adap = qcom_battmgr_effective_usb_type(battmgr);
	switch (adap) {
	case POWER_SUPPLY_USB_TYPE_SDP:
		return "USB";
	case POWER_SUPPLY_USB_TYPE_CDP:
		return "USB_CDP";
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_ACA:
	case POWER_SUPPLY_USB_TYPE_C:
	case QCOM_ADSP_USB_TYPE_APPLE_BRICK:
	case POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID:
		return "USB_DCP";
	case POWER_SUPPLY_USB_TYPE_PD:
	case POWER_SUPPLY_USB_TYPE_PD_DRP:
	case POWER_SUPPLY_USB_TYPE_PD_PPS:
		return "USB_PD";
	case QCOM_ADSP_USB_TYPE_HVDCP:
		return "USB_HVDCP";
	case QCOM_ADSP_USB_TYPE_HVDCP_3:
		return "USB_HVDCP_3";
	case QCOM_ADSP_USB_TYPE_HVDCP_3P5:
		return "USB_HVDCP_3P5";
	case QCOM_ADSP_USB_TYPE_FLOAT:
		return "USB_FLOAT";
	default:
		return "Unknown";
	}
}

static bool qcom_battmgr_update_usb_psy_type(struct qcom_battmgr *battmgr,
					     unsigned int adap)
{
	enum power_supply_type new_type = qcom_battmgr_adap_to_psy_type(adap);

	if (battmgr->usb_psy_desc.type != new_type) {
		battmgr->usb_psy_desc.type = new_type;
		return true;
	}
	return false;
}

static int qcom_battmgr_apply_usb_icl_locked(struct qcom_battmgr *battmgr, int icl_ua)
{
	unsigned int eff;
	u32 send_val;
	bool allow = false;
	int ret;

	if (!READ_ONCE(battmgr->service_up))
		return -EAGAIN;

	/* Skip transient USB suspend (2 mA) and pre-enumeration (100 mA) draws */
	if (icl_ua == 2000 || icl_ua == 100000)
		return 0;

	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_ONLINE, 0);
	if (ret < 0)
		return ret;
	if (!battmgr->usb.online)
		return 0;

	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_ADAP_TYPE, 0);
	if (ret < 0)
		return ret;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_TYPE, 0);
	if (ret < 0)
		return ret;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_VOLT_MAX, 0);
	if (ret < 0)
		return ret;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_CURR_MAX, 0);
	if (ret < 0)
		return ret;

	eff = qcom_battmgr_effective_usb_type(battmgr);
	switch (eff) {
	case POWER_SUPPLY_USB_TYPE_SDP:
	case POWER_SUPPLY_USB_TYPE_CDP:
	case QCOM_ADSP_USB_TYPE_FLOAT:
		allow = true;
		break;
	case POWER_SUPPLY_USB_TYPE_C:
		allow = (icl_ua > 0 &&
			 battmgr->usb.voltage_max <= 5500000 &&
			 battmgr->usb.current_max <= 1500000);
		break;
	case POWER_SUPPLY_USB_TYPE_UNKNOWN:
		allow = (icl_ua > 0 && battmgr->usb.voltage_max <= 5500000);
		break;
	default:
		/*
		 * Never write USB_INPUT_CURR_LIMIT for PD, PD_DRP, PD_PPS, DCP,
		 * HVDCP, or other high-power adapters.
		 */
		allow = false;
		break;
	}

	if (!allow)
		return 0;

	send_val = (icl_ua < 0) ? U32_MAX : (u32)icl_ua;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_SET,
					    USB_INPUT_CURR_LIMIT, send_val);
	if (!ret)
		qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
					      USB_INPUT_CURR_LIMIT, 0);

	return ret;
}

static int qcom_battmgr_usb_is_writeable(struct power_supply *psy,
					 enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		return 1;
	default:
		return 0;
	}
}

static int qcom_battmgr_usb_set_property(struct power_supply *psy,
					 enum power_supply_property psp,
					 const union power_supply_propval *val)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);
	int ret;

	if (psp != POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)
		return -EINVAL;

	mutex_lock(&battmgr->lock);
	battmgr->pending_usb_icl = val->intval;
	battmgr->has_pending_usb_icl = true;
	ret = qcom_battmgr_apply_usb_icl_locked(battmgr, val->intval);
	if (!ret && battmgr->usb.online)
		battmgr->has_pending_usb_icl = false;
	mutex_unlock(&battmgr->lock);

	if (!ret)
		mod_delayed_work(battmgr->wq, &battmgr->state_work, msecs_to_jiffies(200));

	return ret;
}

static ssize_t quick_charge_type_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->quick_charge_type));
}
static DEVICE_ATTR_RO(quick_charge_type);

static ssize_t power_max_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->power_max_w));
}
static DEVICE_ATTR_RO(power_max);

static ssize_t real_type_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%s\n", qcom_battmgr_adap_to_real_type(battmgr));
}
static DEVICE_ATTR_RO(real_type);

static ssize_t pd_verified_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->pd_verified));
}
static DEVICE_ATTR_RO(pd_verified);

static ssize_t soc_decimal_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->soc_decimal));
}
static DEVICE_ATTR_RO(soc_decimal);

static ssize_t soc_decimal_rate_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->soc_decimal_rate));
}
static DEVICE_ATTR_RO(soc_decimal_rate);

static ssize_t moisture_detection_en_show(struct device *dev,
					  struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ret;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
					    USB_MOISTURE_DET_EN, 0);
	mutex_unlock(&battmgr->lock);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%u\n", READ_ONCE(battmgr->usb.moisture_det_en));
}

static ssize_t moisture_detection_en_store(struct device *dev,
					   struct device_attribute *attr,
					   const char *buf, size_t count)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool val;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret < 0)
		return ret;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_SET,
					    USB_MOISTURE_DET_EN, val ? 1 : 0);
	if (!ret)
		battmgr->usb.moisture_det_en = val ? 1 : 0;
	mutex_unlock(&battmgr->lock);
	if (ret < 0)
		return ret;

	mod_delayed_work(battmgr->wq, &battmgr->state_work, msecs_to_jiffies(200));
	return count;
}
static DEVICE_ATTR_RW(moisture_detection_en);

static ssize_t moisture_detection_status_show(struct device *dev,
					      struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	int ret;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
					    USB_MOISTURE_DET_STS, 0);
	mutex_unlock(&battmgr->lock);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%u\n", READ_ONCE(battmgr->usb.moisture_det_sts));
}
static DEVICE_ATTR_RO(moisture_detection_status);

static struct attribute *qcom_battmgr_usb_attrs[] = {
	&dev_attr_quick_charge_type.attr,
	&dev_attr_power_max.attr,
	&dev_attr_real_type.attr,
	&dev_attr_pd_verified.attr,
	&dev_attr_soc_decimal.attr,
	&dev_attr_soc_decimal_rate.attr,
	&dev_attr_moisture_detection_en.attr,
	&dev_attr_moisture_detection_status.attr,
	NULL,
};
ATTRIBUTE_GROUPS(qcom_battmgr_usb);

static ssize_t signal_strength_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->wls_signal_strength));
}
static DEVICE_ATTR_RO(signal_strength);

static ssize_t tx_adapter_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(battmgr->tx_adapter));
}
static DEVICE_ATTR_RO(tx_adapter);

static int qcom_battmgr_request_oem_param(struct qcom_battmgr *battmgr, u32 param, u32 *val)
{
	struct qcom_battmgr_oem_param_request request = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_REQ_RESP),
		.hdr.opcode = cpu_to_le32(BATTMGR_OEM_PARAM_REQ),
		.cmd = cpu_to_le32(0),
		.reserved = cpu_to_le32(0),
		.sub_id = cpu_to_le32(0),
		.param = cpu_to_le32(param),
		.value = cpu_to_le32(0),
	};
	int ret;

	ret = qcom_battmgr_request(battmgr, &request, sizeof(request));
	if (ret < 0)
		return ret;

	if (val)
		*val = battmgr->wireless.oem_param_val;
	return 0;
}

static u32 qcom_battmgr_map_reverse_stat(u32 raw)
{
	/* Matches stock qti_battery_charger mz_reverse_chg_state_show table. */
	static const u8 map[6] = { 1, 1, 0, 0, 0, 2 };

	if (raw >= 1 && raw <= ARRAY_SIZE(map))
		return map[raw - 1];
	return 0;
}

static void qcom_battmgr_emit_reverse_uevent(struct qcom_battmgr *battmgr,
					     int mode, int state)
{
	char env_mode[48];
	char env_state[48];
	char *envp[3];

	if (!battmgr->wls_psy)
		return;

	snprintf(env_mode, sizeof(env_mode), "POWER_SUPPLY_REVERSE_CHG_MODE=%d", mode);
	snprintf(env_state, sizeof(env_state), "POWER_SUPPLY_REVERSE_CHG_STATE=%d", state);

	envp[0] = env_mode;
	envp[1] = env_state;
	envp[2] = NULL;

	kobject_uevent_env(&battmgr->wls_psy->dev.kobj, KOBJ_CHANGE, envp);
}

static ssize_t reverse_chg_enable_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool en;

	mutex_lock(&battmgr->lock);
	qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET,
				      WLS_BOOST_EN, 0);
	en = battmgr->wireless.reverse_chg_en;
	mutex_unlock(&battmgr->lock);

	return sysfs_emit(buf, "%d\n", en ? 1 : 0);
}

static ssize_t reverse_chg_enable_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	bool en;
	int ret;

	if (kstrtobool(buf, &en))
		return -EINVAL;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_SET,
					    WLS_BOOST_EN, en ? 1 : 0);
	if (ret >= 0) {
		battmgr->wireless.reverse_chg_en = en;
		battmgr->wireless.reverse_chg_stat = en ? 1 : 0;
	}
	mutex_unlock(&battmgr->lock);

	if (ret < 0)
		return ret;

	qcom_battmgr_emit_reverse_uevent(battmgr, en ? 1 : 0, 0);
	if (battmgr->wls_psy)
		power_supply_changed(battmgr->wls_psy);
	if (battmgr->wq && READ_ONCE(battmgr->service_up))
		queue_delayed_work(battmgr->wq, &battmgr->state_work,
				   msecs_to_jiffies(300));

	return count;
}
static DEVICE_ATTR_RW(reverse_chg_enable);

static ssize_t wireless_boost_en_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return reverse_chg_enable_show(dev, attr, buf);
}

static ssize_t wireless_boost_en_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t count)
{
	return reverse_chg_enable_store(dev, attr, buf, count);
}
static DEVICE_ATTR_RW(wireless_boost_en);

static ssize_t reverse_chg_stat_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(dev_get_drvdata(dev));
	u32 raw = 0, stat;
	int ret;

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_oem_param(battmgr, BATTMGR_OEM_PARAM_GET_REV_STATE, &raw);
	if (ret >= 0) {
		stat = qcom_battmgr_map_reverse_stat(raw);
		battmgr->wireless.reverse_chg_stat = stat;
	} else {
		stat = battmgr->wireless.reverse_chg_stat;
	}
	mutex_unlock(&battmgr->lock);

	return sysfs_emit(buf, "%u\n", stat);
}
static DEVICE_ATTR_RO(reverse_chg_stat);

static struct attribute *qcom_battmgr_wls_attrs[] = {
	&dev_attr_signal_strength.attr,
	&dev_attr_tx_adapter.attr,
	&dev_attr_reverse_chg_enable.attr,
	&dev_attr_reverse_chg_stat.attr,
	&dev_attr_wireless_boost_en.attr,
	NULL,
};
ATTRIBUTE_GROUPS(qcom_battmgr_wls);

static const struct power_supply_desc sm8350_usb_psy_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = sm8350_usb_props,
	.num_properties = ARRAY_SIZE(sm8350_usb_props),
	.get_property = qcom_battmgr_usb_get_property,
	.set_property = qcom_battmgr_usb_set_property,
	.property_is_writeable = qcom_battmgr_usb_is_writeable,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP)     |
		     BIT(POWER_SUPPLY_USB_TYPE_ACA)     |
		     BIT(POWER_SUPPLY_USB_TYPE_C)       |
		     BIT(POWER_SUPPLY_USB_TYPE_PD)      |
		     BIT(POWER_SUPPLY_USB_TYPE_PD_DRP)  |
		     BIT(POWER_SUPPLY_USB_TYPE_PD_PPS)  |
		     BIT(POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID),
};

static const u8 sm8350_wls_prop_map[] = {
	[POWER_SUPPLY_PROP_ONLINE] = WLS_ONLINE,
	[POWER_SUPPLY_PROP_VOLTAGE_NOW] = WLS_VOLT_NOW,
	[POWER_SUPPLY_PROP_VOLTAGE_MAX] = WLS_VOLT_MAX,
	[POWER_SUPPLY_PROP_CURRENT_NOW] = WLS_CURR_NOW,
	[POWER_SUPPLY_PROP_CURRENT_MAX] = WLS_CURR_MAX,
};

static int qcom_battmgr_wls_sm8350_update(struct qcom_battmgr *battmgr,
					  enum power_supply_property psp)
{
	unsigned int prop;
	int ret;

	if (psp >= ARRAY_SIZE(sm8350_wls_prop_map))
		return -EINVAL;

	prop = sm8350_wls_prop_map[psp];

	mutex_lock(&battmgr->lock);
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, prop, 0);
	mutex_unlock(&battmgr->lock);

	return ret;
}

static int qcom_battmgr_wls_get_property(struct power_supply *psy,
					 enum power_supply_property psp,
					 union power_supply_propval *val)
{
	struct qcom_battmgr *battmgr = power_supply_get_drvdata(psy);
	int ret;

	if (!battmgr->service_up)
		return -EAGAIN;

	if (battmgr->variant == QCOM_BATTMGR_SC8280XP ||
	    battmgr->variant == QCOM_BATTMGR_X1E80100)
		ret = qcom_battmgr_bat_sc8280xp_update(battmgr, psp);
	else
		ret = qcom_battmgr_wls_sm8350_update(battmgr, psp);
	if (ret < 0)
		return ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = battmgr->wireless.online;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = battmgr->wireless.voltage_now;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		val->intval = battmgr->wireless.voltage_max;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = battmgr->wireless.current_now;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = battmgr->wireless.current_max;
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static const enum power_supply_property sc8280xp_wls_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static const struct power_supply_desc sc8280xp_wls_psy_desc = {
	.name = "qcom-battmgr-wls",
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = sc8280xp_wls_props,
	.num_properties = ARRAY_SIZE(sc8280xp_wls_props),
	.get_property = qcom_battmgr_wls_get_property,
};

static const enum power_supply_property sm8350_wls_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
};

static const struct power_supply_desc sm8350_wls_psy_desc = {
	.name = "wireless",
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = sm8350_wls_props,
	.num_properties = ARRAY_SIZE(sm8350_wls_props),
	.get_property = qcom_battmgr_wls_get_property,
};

static BLOCKING_NOTIFIER_HEAD(hboost_notifier);

int register_hboost_event_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_register(&hboost_notifier, nb);
}
EXPORT_SYMBOL(register_hboost_event_notifier);

int unregister_hboost_event_notifier(struct notifier_block *nb)
{
	return blocking_notifier_chain_unregister(&hboost_notifier, nb);
}
EXPORT_SYMBOL(unregister_hboost_event_notifier);

static void qcom_battmgr_hboost_worker(struct work_struct *work)
{
	struct qcom_battmgr *battmgr = container_of(work, struct qcom_battmgr, hboost_work);
	u32 vmax_mv = atomic_read(&battmgr->hboost_vmax_mv);

	blocking_notifier_call_chain(&hboost_notifier, VMAX_CLAMP, &vmax_mv);
}

static void qcom_battmgr_notification(struct qcom_battmgr *battmgr,
				      const struct qcom_battmgr_message *msg,
				      int len)
{
	size_t payload_len = len - sizeof(struct pmic_glink_hdr);
	unsigned int notification;

	if (payload_len != sizeof(msg->notification)) {
		dev_warn(battmgr->dev, "ignoring notification with invalid length\n");
		return;
	}

	notification = le32_to_cpu(msg->notification);
	if ((notification & 0xffff) == NOTIF_HBOOST_VMAX_CLAMP) {
		atomic_set(&battmgr->hboost_vmax_mv, (notification >> 16) & 0xffff);
		queue_work(battmgr->wq, &battmgr->hboost_work);
		return;
	}

	notification &= 0xff;
	switch (notification) {
	case NOTIF_BAT_INFO:
		battmgr->info.valid = false;
		fallthrough;
	case NOTIF_BAT_STATUS:
	case NOTIF_BAT_PROPERTY:
	case NOTIF_BAT_CHARGING_STATE:
		power_supply_changed(battmgr->bat_psy);
		if (battmgr->variant == QCOM_BATTMGR_SM8350 ||
		    battmgr->variant == QCOM_BATTMGR_SM8550)
			mod_delayed_work(battmgr->wq, &battmgr->state_work,
					 msecs_to_jiffies(100));
		break;
	case NOTIF_USB_PROPERTY:
		power_supply_changed(battmgr->usb_psy);
		if (battmgr->variant == QCOM_BATTMGR_SM8350 ||
		    battmgr->variant == QCOM_BATTMGR_SM8550)
			mod_delayed_work(battmgr->wq, &battmgr->state_work,
					 msecs_to_jiffies(50));
		break;
	case NOTIF_WLS_PROPERTY:
		power_supply_changed(battmgr->wls_psy);
		if (battmgr->variant == QCOM_BATTMGR_SM8350 ||
		    battmgr->variant == QCOM_BATTMGR_SM8550)
			mod_delayed_work(battmgr->wq, &battmgr->state_work,
					 msecs_to_jiffies(50));
		break;
	default:
		dev_err(battmgr->dev, "unknown notification: %#x\n", notification);
		break;
	}
}

static void qcom_battmgr_sc8280xp_strcpy(char *dest, const char *src)
{
	size_t len = src[0];

	/* Some firmware versions return Pascal-style strings */
	if (len < BATTMGR_STRING_LEN && len == strnlen(src + 1, BATTMGR_STRING_LEN - 1)) {
		memcpy(dest, src + 1, len);
		dest[len] = '\0';
	} else {
		memcpy(dest, src, BATTMGR_STRING_LEN);
	}
}

static unsigned int qcom_battmgr_sc8280xp_parse_technology(const char *chemistry)
{
	if ((!strncmp(chemistry, "LIO", BATTMGR_CHEMISTRY_LEN)) ||
	    (!strncmp(chemistry, "OOI", BATTMGR_CHEMISTRY_LEN)))
		return POWER_SUPPLY_TECHNOLOGY_LION;
	if (!strncmp(chemistry, "LIP", BATTMGR_CHEMISTRY_LEN) ||
	    !strncmp(chemistry, "LiP", BATTMGR_CHEMISTRY_LEN))
		return POWER_SUPPLY_TECHNOLOGY_LIPO;

	pr_err("Unknown battery technology '%s'\n", chemistry);
	return POWER_SUPPLY_TECHNOLOGY_UNKNOWN;
}

static unsigned int qcom_battmgr_sc8280xp_convert_temp(unsigned int temperature)
{
	return DIV_ROUND_CLOSEST(temperature, 10);
}

static void qcom_battmgr_sc8280xp_callback(struct qcom_battmgr *battmgr,
					   const struct qcom_battmgr_message *resp,
					   size_t len)
{
	unsigned int opcode = le32_to_cpu(resp->hdr.opcode);
	unsigned int source;
	unsigned int state;
	size_t payload_len = len - sizeof(struct pmic_glink_hdr);

	if (payload_len < sizeof(__le32)) {
		dev_warn(battmgr->dev, "invalid payload length for %#x: %zd\n",
			 opcode, len);
		return;
	}

	switch (opcode) {
	case BATTMGR_REQUEST_NOTIFICATION:
		battmgr->error = 0;
		break;
	case BATTMGR_BAT_INFO:
		/* some firmware versions report an extra __le32 at the end of the payload */
		if (payload_len != sizeof(resp->info) &&
		    payload_len != (sizeof(resp->info) + sizeof(__le32))) {
			dev_warn(battmgr->dev,
				 "invalid payload length for battery information request: %zd\n",
				 payload_len);
			battmgr->error = -ENODATA;
			return;
		}

		battmgr->unit = le32_to_cpu(resp->info.power_unit);

		battmgr->info.present = true;
		battmgr->info.design_capacity = le32_to_cpu(resp->info.design_capacity) * 1000;
		battmgr->info.last_full_capacity = le32_to_cpu(resp->info.last_full_capacity) * 1000;
		battmgr->info.voltage_max_design = le32_to_cpu(resp->info.design_voltage) * 1000;
		battmgr->info.capacity_low = le32_to_cpu(resp->info.capacity_low) * 1000;
		battmgr->info.cycle_count = le32_to_cpu(resp->info.cycle_count);
		qcom_battmgr_sc8280xp_strcpy(battmgr->info.model_number, resp->info.model_number);
		qcom_battmgr_sc8280xp_strcpy(battmgr->info.serial_number, resp->info.serial_number);
		battmgr->info.technology = qcom_battmgr_sc8280xp_parse_technology(resp->info.battery_chemistry);
		qcom_battmgr_sc8280xp_strcpy(battmgr->info.oem_info, resp->info.oem_info);
		battmgr->info.day = resp->info.day;
		battmgr->info.month = resp->info.month;
		battmgr->info.year = le16_to_cpu(resp->info.year);
		break;
	case BATTMGR_BAT_STATUS:
		if (payload_len != sizeof(resp->status)) {
			dev_warn(battmgr->dev,
				 "invalid payload length for battery status request: %zd\n",
				 payload_len);
			battmgr->error = -ENODATA;
			return;
		}

		state = le32_to_cpu(resp->status.battery_state);
		if (state & BIT(0))
			battmgr->status.status = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (state & BIT(1))
			battmgr->status.status = POWER_SUPPLY_STATUS_CHARGING;
		else
			battmgr->status.status = POWER_SUPPLY_STATUS_NOT_CHARGING;

		battmgr->status.capacity = le32_to_cpu(resp->status.capacity) * 1000;
		battmgr->status.power_now = le32_to_cpu(resp->status.rate) * 1000;
		battmgr->status.voltage_now = le32_to_cpu(resp->status.battery_voltage) * 1000;
		battmgr->status.temperature = qcom_battmgr_sc8280xp_convert_temp(le32_to_cpu(resp->status.temperature));

		source = le32_to_cpu(resp->status.charging_source);
		battmgr->ac.online = source == BATTMGR_CHARGING_SOURCE_AC;
		battmgr->usb.online = source == BATTMGR_CHARGING_SOURCE_USB;
		battmgr->wireless.online = source == BATTMGR_CHARGING_SOURCE_WIRELESS;
		if (battmgr->info.last_full_capacity != 0) {
			/*
			 * 100 * battmgr->status.capacity can overflow a 32bit
			 * unsigned integer. FW readings are in m{W/A}h, which
			 * are multiplied by 1000 converting them to u{W/A}h,
			 * the format the power_supply API expects.
			 * To avoid overflow use the original value for dividend
			 * and convert the divider back to m{W/A}h, which can be
			 * done without any loss of precision.
			 */
			battmgr->status.percent =
				(100 * le32_to_cpu(resp->status.capacity)) /
				(battmgr->info.last_full_capacity / 1000);
		} else {
			/*
			 * Let the sysfs handler know no data is available at
			 * this time.
			 */
			battmgr->status.percent = (unsigned int)-1;
		}
		break;
	case BATTMGR_BAT_DISCHARGE_TIME:
		battmgr->status.discharge_time = le32_to_cpu(resp->time);
		break;
	case BATTMGR_BAT_CHARGE_TIME:
		battmgr->status.charge_time = le32_to_cpu(resp->time);
		break;
	case BATTMGR_CHG_CTRL_LIMIT_EN:
		battmgr->error = 0;
		break;
	default:
		dev_warn(battmgr->dev, "unknown message %#x\n", opcode);
		break;
	}

	complete(&battmgr->ack);
}

static unsigned int qcom_battmgr_clamp_pos_u32(__le32 raw, unsigned int max_val)
{
	s32 sval = (s32)le32_to_cpu(raw);

	if (sval <= 0 || (unsigned int)sval > max_val)
		return 0;
	return (unsigned int)sval;
}

static int qcom_battmgr_clamp_signed_s32(__le32 raw, int max_abs)
{
	s32 sval = (s32)le32_to_cpu(raw);

	if (sval > max_abs || sval < -max_abs)
		return 0;
	return sval;
}

static void qcom_battmgr_sm8350_callback(struct qcom_battmgr *battmgr,
					 const struct qcom_battmgr_message *resp,
					 size_t len)
{
	unsigned int property;
	unsigned int opcode = le32_to_cpu(resp->hdr.opcode);
	size_t payload_len = len - sizeof(struct pmic_glink_hdr);
	unsigned long flags;
	unsigned int val;

	if (opcode == BATTMGR_OEM_EVENT_UNSOL) {
		if (payload_len >= sizeof(resp->oem_unsol) &&
		    le32_to_cpu(resp->oem_unsol.event_type) == BATTMGR_OEM_EVENT_WLS_REV) {
			u32 stat = qcom_battmgr_map_reverse_stat(resp->oem_unsol.status);

			spin_lock_irqsave(&battmgr->resp_lock, flags);
			battmgr->wireless.reverse_chg_stat = stat;
			spin_unlock_irqrestore(&battmgr->resp_lock, flags);
			if (battmgr->wq && READ_ONCE(battmgr->service_up))
				queue_delayed_work(battmgr->wq, &battmgr->state_work, 0);
		}
		return;
	}

	if (payload_len < sizeof(__le32)) {
		dev_warn(battmgr->dev, "invalid payload length for %#x: %zd\n",
			 opcode, len);
		return;
	}

	spin_lock_irqsave(&battmgr->resp_lock, flags);
	if (!battmgr->expected_opcode || opcode != battmgr->expected_opcode) {
		spin_unlock_irqrestore(&battmgr->resp_lock, flags);
		return;
	}

	switch (opcode) {
	case BATTMGR_BAT_PROPERTY_GET:
		property = le32_to_cpu(resp->intval.property);
		if (property != battmgr->expected_property)
			goto out_unlock;
		if (property == BATT_MODEL_NAME) {
			if (payload_len != sizeof(resp->strval)) {
				dev_warn(battmgr->dev,
					 "invalid payload length for BATT_MODEL_NAME request: %zd\n",
					 payload_len);
				battmgr->error = -ENODATA;
				goto out_complete;
			}
		} else {
			if (payload_len != sizeof(resp->intval)) {
				dev_warn(battmgr->dev,
					 "invalid payload length for %#x request: %zd\n",
					 property, payload_len);
				battmgr->error = -ENODATA;
				goto out_complete;
			}

			battmgr->error = le32_to_cpu(resp->intval.result);
			if (battmgr->error)
				goto out_complete;
		}

		switch (property) {
		case BATT_STATUS:
			battmgr->status.status = le32_to_cpu(resp->intval.value);
			break;
		case BATT_HEALTH:
			battmgr->status.health = le32_to_cpu(resp->intval.value);
			break;
		case BATT_PRESENT:
			battmgr->info.present = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_TYPE:
			battmgr->info.charge_type = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CAPACITY:
			val = le32_to_cpu(resp->intval.value);
			battmgr->status.raw_capacity = val;
			battmgr->status.percent = val / 100;
			break;
		case BATT_SOH:
			battmgr->status.soh_percent = le32_to_cpu(resp->intval.value);
			break;
		case BATT_VOLT_OCV:
			battmgr->status.voltage_ocv =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BAT_UV);
			break;
		case BATT_VOLT_NOW:
			battmgr->status.voltage_now =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BAT_UV);
			break;
		case BATT_VOLT_MAX:
			battmgr->info.voltage_max =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BAT_UV);
			break;
		case BATT_CURR_NOW:
			battmgr->status.current_now =
				qcom_battmgr_clamp_signed_s32(resp->intval.value,
							      QCOM_BATTMGR_MAX_BAT_UA);
			break;
		case BATT_TEMP:
			val = le32_to_cpu(resp->intval.value);
			battmgr->status.temperature = DIV_ROUND_CLOSEST((s32)val, 10);
			break;
		case BATT_TECHNOLOGY:
			battmgr->info.technology = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_COUNTER:
			battmgr->info.charge_count = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CYCLE_COUNT:
			battmgr->info.cycle_count = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_FULL_DESIGN:
			battmgr->info.design_capacity = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_FULL:
			battmgr->info.last_full_capacity = le32_to_cpu(resp->intval.value);
			break;
		case BATT_MODEL_NAME:
			strscpy(battmgr->info.model_number, resp->strval.model, BATTMGR_STRING_LEN);
			break;
		case BATT_TTF_AVG:
			battmgr->status.charge_time = le32_to_cpu(resp->intval.value);
			break;
		case BATT_TTE_AVG:
			battmgr->status.discharge_time = le32_to_cpu(resp->intval.value);
			break;
		case BATT_RESISTANCE:
			battmgr->status.resistance = le32_to_cpu(resp->intval.value);
			break;
		case BATT_POWER_NOW:
			battmgr->status.power_now = (s32)le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_CTRL_START_THR:
			battmgr->info.charge_ctrl_start = le32_to_cpu(resp->intval.value);
			break;
		case BATT_CHG_CTRL_END_THR:
			battmgr->info.charge_ctrl_end = le32_to_cpu(resp->intval.value);
			break;
		default:
			dev_warn(battmgr->dev, "unknown property %#x\n", property);
			break;
		}
		break;
	case BATTMGR_USB_PROPERTY_GET:
		property = le32_to_cpu(resp->intval.property);
		if (property != battmgr->expected_property)
			goto out_unlock;
		if (payload_len != sizeof(resp->intval)) {
			dev_warn(battmgr->dev,
				 "invalid payload length for %#x request: %zd\n",
				 property, payload_len);
			battmgr->error = -ENODATA;
			goto out_complete;
		}

		battmgr->error = le32_to_cpu(resp->intval.result);
		if (battmgr->error)
			goto out_complete;

		switch (property) {
		case USB_ONLINE:
			battmgr->usb.online = le32_to_cpu(resp->intval.value);
			break;
		case USB_VOLT_NOW:
			battmgr->usb.voltage_now =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UV);
			break;
		case USB_VOLT_MAX:
			battmgr->usb.voltage_max =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UV);
			break;
		case USB_CURR_NOW:
			battmgr->usb.current_now =
				qcom_battmgr_clamp_signed_s32(resp->intval.value,
							      QCOM_BATTMGR_MAX_BUS_UA);
			break;
		case USB_CURR_MAX:
			battmgr->usb.current_max =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UA);
			break;
		case USB_INPUT_CURR_LIMIT:
			battmgr->usb.current_limit =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UA);
			break;
		case USB_TYPE:
			val = le32_to_cpu(resp->intval.value);
			battmgr->usb.usb_type = qcom_battmgr_sanitize_usb_type(val);
			qcom_battmgr_update_usb_psy_type(battmgr,
							 qcom_battmgr_effective_usb_type(battmgr));
			break;
		case USB_ADAP_TYPE:
			val = le32_to_cpu(resp->intval.value);
			battmgr->usb.adap_type = val;
			qcom_battmgr_update_usb_psy_type(battmgr,
							 qcom_battmgr_effective_usb_type(battmgr));
			break;
		case USB_MOISTURE_DET_EN:
			battmgr->usb.moisture_det_en = le32_to_cpu(resp->intval.value);
			break;
		case USB_MOISTURE_DET_STS:
			battmgr->usb.moisture_det_sts = le32_to_cpu(resp->intval.value);
			break;
		default:
			dev_warn(battmgr->dev, "unknown property %#x\n", property);
			break;
		}
		break;
	case BATTMGR_WLS_PROPERTY_GET:
		property = le32_to_cpu(resp->intval.property);
		if (property != battmgr->expected_property)
			goto out_unlock;
		if (payload_len != sizeof(resp->intval)) {
			dev_warn(battmgr->dev,
				 "invalid payload length for %#x request: %zd\n",
				 property, payload_len);
			battmgr->error = -ENODATA;
			goto out_complete;
		}

		battmgr->error = le32_to_cpu(resp->intval.result);
		if (battmgr->error)
			goto out_complete;

		switch (property) {
		case WLS_ONLINE:
			battmgr->wireless.online = le32_to_cpu(resp->intval.value);
			break;
		case WLS_VOLT_NOW:
			battmgr->wireless.voltage_now =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UV);
			break;
		case WLS_VOLT_MAX:
			battmgr->wireless.voltage_max =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UV);
			break;
		case WLS_CURR_NOW:
			battmgr->wireless.current_now =
				qcom_battmgr_clamp_signed_s32(resp->intval.value,
							      QCOM_BATTMGR_MAX_BUS_UA);
			break;
		case WLS_CURR_MAX:
			battmgr->wireless.current_max =
				qcom_battmgr_clamp_pos_u32(resp->intval.value,
							   QCOM_BATTMGR_MAX_BUS_UA);
			break;
		case WLS_BOOST_EN:
			battmgr->wireless.reverse_chg_en = !!le32_to_cpu(resp->intval.value);
			break;
		default:
			dev_warn(battmgr->dev, "unknown property %#x\n", property);
			break;
		}
		break;
	case BATTMGR_OEM_PARAM_REQ:
		if (payload_len != sizeof(resp->oem_param)) {
			battmgr->error = -ENODATA;
			goto out_complete;
		}
		battmgr->wireless.oem_param_val = le32_to_cpu(resp->oem_param.value);
		battmgr->error = 0;
		break;
	case BATTMGR_BAT_PROPERTY_SET:
	case BATTMGR_USB_PROPERTY_SET:
	case BATTMGR_WLS_PROPERTY_SET:
		if (payload_len == sizeof(resp->intval)) {
			property = le32_to_cpu(resp->intval.property);
			if (property != battmgr->expected_property)
				goto out_unlock;
			battmgr->error = (int)le32_to_cpu(resp->intval.result);
		} else {
			battmgr->error = (int)le32_to_cpu(resp->time);
		}
		break;
	case BATTMGR_REQUEST_NOTIFICATION:
	case BATTMGR_CHG_CTRL_LIMIT_EN:
		battmgr->error = 0;
		break;
	default:
		dev_dbg(battmgr->dev, "ignoring unknown message %#x\n", opcode);
		goto out_unlock;
	}

out_complete:
	complete(&battmgr->ack);
out_unlock:
	spin_unlock_irqrestore(&battmgr->resp_lock, flags);
}

static void qcom_battmgr_callback(const void *data, size_t len, void *priv)
{
	const struct pmic_glink_hdr *hdr = data;
	struct qcom_battmgr *battmgr = priv;
	unsigned int opcode = le32_to_cpu(hdr->opcode);

	if (opcode == BATTMGR_NOTIFICATION)
		qcom_battmgr_notification(battmgr, data, len);
	else if (battmgr->variant == QCOM_BATTMGR_SC8280XP ||
		 battmgr->variant == QCOM_BATTMGR_X1E80100)
		qcom_battmgr_sc8280xp_callback(battmgr, data, len);
	else
		qcom_battmgr_sm8350_callback(battmgr, data, len);
}

static int qcom_battmgr_snap_wired_watt(int w)
{
	if (w >= 55)
		return 65;
	if (w >= 42)
		return 45;
	if (w >= 32)
		return 33;
	if (w >= 27)
		return 30;
	if (w >= 22)
		return 27;
	if (w >= 15)
		return 18;
	return w;
}

static int qcom_battmgr_snap_wls_watt(int w)
{
	if (w >= 42)
		return 50;
	if (w >= 27)
		return 30;
	if (w >= 18)
		return 20;
	if (w >= 13)
		return 15;
	if (w >= 9)
		return 10;
	return w;
}

static void qcom_battmgr_emit_charge_uevent(struct qcom_battmgr *battmgr,
					    int qc_type, int power_max_w,
					    int pd_verified, int soc_dec,
					    int soc_rate, int tx_adapter)
{
	char env_qc[48];
	char env_pmax[48];
	char env_pdv[48];
	char env_sdec[48];
	char env_srate[48];
	char env_tx[48];
	char *envp[7];

	if (!battmgr->usb_psy)
		return;

	snprintf(env_qc, sizeof(env_qc), "POWER_SUPPLY_QUICK_CHARGE_TYPE=%d", qc_type);
	snprintf(env_pmax, sizeof(env_pmax), "POWER_SUPPLY_POWER_MAX=%d", power_max_w);
	snprintf(env_pdv, sizeof(env_pdv), "POWER_SUPPLY_PD_VERIFIED=%d", pd_verified);
	snprintf(env_sdec, sizeof(env_sdec), "POWER_SUPPLY_SOC_DECIMAL=%d", soc_dec);
	snprintf(env_srate, sizeof(env_srate), "POWER_SUPPLY_SOC_DECIMAL_RATE=%d", soc_rate);
	snprintf(env_tx, sizeof(env_tx), "POWER_SUPPLY_TX_ADAPTER=%d", tx_adapter);

	envp[0] = env_qc;
	envp[1] = env_pmax;
	envp[2] = env_pdv;
	envp[3] = env_sdec;
	envp[4] = env_srate;
	envp[5] = env_tx;
	envp[6] = NULL;

	kobject_uevent_env(&battmgr->usb_psy->dev.kobj, KOBJ_CHANGE, envp);
}

static void qcom_battmgr_state_worker(struct work_struct *work)
{
	struct qcom_battmgr *battmgr = container_of(to_delayed_work(work),
						    struct qcom_battmgr, state_work);
	enum power_supply_type old_psy_type;
	bool old_online, online_now, psy_type_changed, tier_changed, re_poll = false;
	int old_qc, old_pmax, old_tx;
	int new_qc = 0, new_pmax = 0, new_pdv = 0, new_sdec = 0, new_srate = 0;
	int new_tx = 0, new_sig = 0;
	u64 bat_live_mw = 0;
	int ret;

	if (!READ_ONCE(battmgr->service_up))
		return;

	mutex_lock(&battmgr->lock);
	if (!READ_ONCE(battmgr->service_up))
		goto out_unlock;

	old_psy_type = battmgr->usb_psy_desc.type;
	old_online = battmgr->was_online;
	old_qc = battmgr->quick_charge_type;
	old_pmax = battmgr->power_max_w;
	old_tx = battmgr->tx_adapter;

	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_ONLINE, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_ADAP_TYPE, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_TYPE, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_VOLT_NOW, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_VOLT_MAX, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_CURR_NOW, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_CURR_MAX, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_INPUT_CURR_LIMIT, 0);
	if (ret < 0)
		goto out_unlock;
	/* Optional moisture/LPD status query; ignore -ENODATA on platforms without it */
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET, USB_MOISTURE_DET_STS, 0);
	if (ret == -ETIMEDOUT || ret == -EAGAIN || ret == -ECONNRESET)
		goto out_unlock;

	if (battmgr->usb.online && battmgr->has_pending_usb_icl) {
		battmgr->has_pending_usb_icl = false;
		ret = qcom_battmgr_apply_usb_icl_locked(battmgr, battmgr->pending_usb_icl);
		if (ret == -ETIMEDOUT || ret == -EAGAIN || ret == -ECONNRESET)
			goto out_unlock;
		if (!ret) {
			ret = qcom_battmgr_request_property(battmgr, BATTMGR_USB_PROPERTY_GET,
							    USB_CURR_NOW, 0);
			if (ret < 0)
				goto out_unlock;
		}
	}

	ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, WLS_ONLINE, 0);
	if (ret < 0)
		goto out_unlock;
	if (battmgr->wireless.online) {
		ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, WLS_VOLT_NOW, 0);
		if (ret < 0)
			goto out_unlock;
		ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, WLS_VOLT_MAX, 0);
		if (ret < 0)
			goto out_unlock;
		ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, WLS_CURR_NOW, 0);
		if (ret < 0)
			goto out_unlock;
		ret = qcom_battmgr_request_property(battmgr, BATTMGR_WLS_PROPERTY_GET, WLS_CURR_MAX, 0);
		if (ret < 0)
			goto out_unlock;
	}

	ret = qcom_battmgr_request_property(battmgr, BATTMGR_BAT_PROPERTY_GET, BATT_STATUS, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_BAT_PROPERTY_GET, BATT_CAPACITY, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_BAT_PROPERTY_GET, BATT_VOLT_NOW, 0);
	if (ret < 0)
		goto out_unlock;
	ret = qcom_battmgr_request_property(battmgr, BATTMGR_BAT_PROPERTY_GET, BATT_CURR_NOW, 0);
	if (ret < 0)
		goto out_unlock;

	new_sdec = battmgr->status.raw_capacity % 100;
	online_now = battmgr->usb.online || battmgr->wireless.online;

	if (battmgr->status.current_now > 0 && battmgr->status.voltage_now > 0) {
		bat_live_mw = div_u64((u64)battmgr->status.voltage_now *
				      (u32)battmgr->status.current_now, 1000000000ULL);
		bat_live_mw = div_u64(bat_live_mw * 108ULL, 100ULL);
	}

	if (!online_now) {
		battmgr->peak_power_w = 0;
		battmgr->settle_polls = 0;
		if (old_online)
			battmgr->has_pending_usb_icl = false;
		if (!battmgr->usb.online) {
			battmgr->usb.adap_type = 0;
			battmgr->usb.usb_type = 0;
			qcom_battmgr_update_usb_psy_type(battmgr, 0);
		}
	} else {
		if (!old_online) {
			battmgr->peak_power_w = 0;
			battmgr->settle_polls = QCOM_BATTMGR_SETTLE_POLLS;
		}

		if (battmgr->usb.online) {
			unsigned int adap = qcom_battmgr_effective_usb_type(battmgr);
			bool is_sdp = (adap == POWER_SUPPLY_USB_TYPE_SDP ||
				       adap == POWER_SUPPLY_USB_TYPE_CDP ||
				       adap == QCOM_ADSP_USB_TYPE_FLOAT);
			bool is_pd = (adap == POWER_SUPPLY_USB_TYPE_PD ||
				      adap == POWER_SUPPLY_USB_TYPE_PD_DRP ||
				      adap == POWER_SUPPLY_USB_TYPE_PD_PPS);
			bool is_hvdcp = (adap == QCOM_ADSP_USB_TYPE_HVDCP ||
					 adap == QCOM_ADSP_USB_TYPE_HVDCP_3 ||
					 adap == QCOM_ADSP_USB_TYPE_HVDCP_3P5);

			if (!is_sdp) {
				u64 neg_mw = 0, usb_live_mw = 0, eff_mw;
				int eff_w;

				if (is_pd || is_hvdcp ||
				    battmgr->usb.voltage_now >= 7500000 ||
				    battmgr->usb.current_max >= 2500000) {
					neg_mw = div_u64((u64)battmgr->usb.voltage_max *
							 battmgr->usb.current_max, 1000000000ULL);
				}
				if (battmgr->usb.voltage_now > 0 && battmgr->usb.current_now > 0) {
					usb_live_mw = div_u64((u64)battmgr->usb.voltage_now *
							      (u32)battmgr->usb.current_now,
							      1000000000ULL);
				}

				eff_mw = max3(neg_mw, usb_live_mw, bat_live_mw);
				eff_w = clamp_t(int, DIV_ROUND_CLOSEST_ULL(eff_mw, 1000ULL),
						0, QCOM_BATTMGR_MAX_WIRED_W);
				if (eff_w > battmgr->peak_power_w)
					battmgr->peak_power_w = eff_w;

				if (battmgr->peak_power_w >= 42) {
					new_qc = 4;
					new_pmax = qcom_battmgr_snap_wired_watt(battmgr->peak_power_w);
					new_pdv = 1;
				} else if (battmgr->peak_power_w >= 26) {
					new_qc = 3;
					new_pmax = qcom_battmgr_snap_wired_watt(battmgr->peak_power_w);
					new_pdv = 1;
				} else if (battmgr->peak_power_w >= 14 || is_hvdcp ||
					   (is_pd && battmgr->usb.voltage_now >= 7500000)) {
					new_qc = 1;
					new_pmax = qcom_battmgr_snap_wired_watt(
							max(battmgr->peak_power_w, 18));
					new_pdv = is_pd ? 1 : 0;
				}
			}
		} else if (battmgr->wireless.online) {
			u64 neg_mw = div_u64((u64)battmgr->wireless.voltage_max *
					     battmgr->wireless.current_max, 1000000000ULL);
			u64 wls_live_mw = 0;
			u64 eff_mw;
			int eff_w;

			if (battmgr->wireless.voltage_now > 0 && battmgr->wireless.current_now > 0)
				wls_live_mw = div_u64((u64)battmgr->wireless.voltage_now *
						      (u32)battmgr->wireless.current_now,
						      1000000000ULL);
			eff_mw = max3(neg_mw, wls_live_mw, bat_live_mw);
			eff_w = clamp_t(int, DIV_ROUND_CLOSEST_ULL(eff_mw, 1000ULL),
					0, QCOM_BATTMGR_MAX_WLS_W);

			new_sig = 2;
			if (eff_w > battmgr->peak_power_w)
				battmgr->peak_power_w = eff_w;

			if (battmgr->peak_power_w >= 38) {
				new_qc = 4;
				new_pmax = qcom_battmgr_snap_wls_watt(battmgr->peak_power_w);
				new_tx = 8;
				new_pdv = 1;
			} else if (battmgr->peak_power_w >= 18) {
				new_qc = 3;
				new_pmax = qcom_battmgr_snap_wls_watt(battmgr->peak_power_w);
				new_tx = 6;
				new_pdv = 1;
			} else if (battmgr->peak_power_w >= 10) {
				new_qc = 1;
				new_pmax = qcom_battmgr_snap_wls_watt(battmgr->peak_power_w);
				new_tx = 3;
			} else {
				new_qc = 0;
				new_pmax = 0;
				new_tx = 2;
			}
		}

		if (new_qc >= 3)
			new_srate = clamp_t(int, new_pmax, 20, 90);

		if (battmgr->settle_polls > 0) {
			battmgr->settle_polls--;
			re_poll = true;
		}
	}

	battmgr->was_online = online_now;
	WRITE_ONCE(battmgr->quick_charge_type, new_qc);
	WRITE_ONCE(battmgr->power_max_w, new_pmax);
	WRITE_ONCE(battmgr->pd_verified, new_pdv);
	WRITE_ONCE(battmgr->soc_decimal, new_sdec);
	WRITE_ONCE(battmgr->soc_decimal_rate, new_srate);
	WRITE_ONCE(battmgr->tx_adapter, new_tx);
	WRITE_ONCE(battmgr->wls_signal_strength, new_sig);

	psy_type_changed = (old_psy_type != battmgr->usb_psy_desc.type);
	tier_changed = (old_qc != new_qc || old_pmax != new_pmax ||
			old_tx != new_tx || old_online != online_now);

	mutex_unlock(&battmgr->lock);

	if (psy_type_changed || tier_changed) {
		if (battmgr->usb_psy)
			power_supply_changed(battmgr->usb_psy);
		if (battmgr->bat_psy)
			power_supply_changed(battmgr->bat_psy);
		qcom_battmgr_emit_charge_uevent(battmgr, new_qc, new_pmax, new_pdv,
						new_sdec, new_srate, new_tx);
	}

	if (re_poll)
		queue_delayed_work(battmgr->wq, &battmgr->state_work,
				   msecs_to_jiffies(QCOM_BATTMGR_SETTLE_MS));
	return;

out_unlock:
	mutex_unlock(&battmgr->lock);
}

static void qcom_battmgr_destroy_wq(void *data)
{
	struct qcom_battmgr *battmgr = data;

	cancel_work_sync(&battmgr->enable_work);
	cancel_delayed_work_sync(&battmgr->state_work);
	cancel_work_sync(&battmgr->hboost_work);
	destroy_workqueue(battmgr->wq);
}

static void qcom_battmgr_enable_worker(struct work_struct *work)
{
	struct qcom_battmgr *battmgr = container_of(work, struct qcom_battmgr, enable_work);
	struct qcom_battmgr_enable_request req = {
		.hdr.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
		.hdr.type = cpu_to_le32(PMIC_GLINK_NOTIFY),
		.hdr.opcode = cpu_to_le32(BATTMGR_REQUEST_NOTIFICATION),
	};
	int ret;

	mutex_lock(&battmgr->lock);
	if (READ_ONCE(battmgr->service_up))
		ret = qcom_battmgr_request(battmgr, &req, sizeof(req));
	else
		ret = -EAGAIN;
	mutex_unlock(&battmgr->lock);
	if (ret)
		dev_err(battmgr->dev, "failed to request power notifications\n");

	if (battmgr->variant == QCOM_BATTMGR_SM8350 ||
	    battmgr->variant == QCOM_BATTMGR_SM8550)
		mod_delayed_work(battmgr->wq, &battmgr->state_work, msecs_to_jiffies(250));
}

static void qcom_battmgr_pdr_notify(void *priv, int state)
{
	struct qcom_battmgr *battmgr = priv;
	unsigned long flags;

	if (state == SERVREG_SERVICE_STATE_UP) {
		WRITE_ONCE(battmgr->service_up, true);
		queue_work(battmgr->wq, &battmgr->enable_work);
	} else {
		WRITE_ONCE(battmgr->service_up, false);
		spin_lock_irqsave(&battmgr->resp_lock, flags);
		if (battmgr->expected_opcode) {
			battmgr->error = -EAGAIN;
			complete(&battmgr->ack);
		}
		spin_unlock_irqrestore(&battmgr->resp_lock, flags);
	}
}

static const struct of_device_id qcom_battmgr_of_variants[] = {
	{ .compatible = "qcom,sc8180x-pmic-glink", .data = (void *)QCOM_BATTMGR_SC8280XP },
	{ .compatible = "qcom,sc8280xp-pmic-glink", .data = (void *)QCOM_BATTMGR_SC8280XP },
	{ .compatible = "qcom,sm8550-pmic-glink", .data = (void *)QCOM_BATTMGR_SM8550 },
	{ .compatible = "qcom,x1e80100-pmic-glink", .data = (void *)QCOM_BATTMGR_X1E80100 },
	/* Unmatched devices falls back to QCOM_BATTMGR_SM8350 */
	{}
};

static char *qcom_battmgr_battery[] = { "battery" };

static int qcom_battmgr_probe(struct auxiliary_device *adev,
			      const struct auxiliary_device_id *id)
{
	const struct power_supply_desc *psy_desc;
	struct power_supply_config psy_cfg_supply = {};
	struct power_supply_config psy_cfg = {};
	const struct of_device_id *match;
	struct qcom_battmgr *battmgr;
	struct device *dev = &adev->dev;
	int ret;

	battmgr = devm_kzalloc(dev, sizeof(*battmgr), GFP_KERNEL);
	if (!battmgr)
		return -ENOMEM;

	battmgr->dev = dev;

	psy_cfg.drv_data = battmgr;
	psy_cfg.fwnode = dev_fwnode(&adev->dev);

	psy_cfg_supply.drv_data = battmgr;
	psy_cfg_supply.fwnode = dev_fwnode(&adev->dev);
	psy_cfg_supply.supplied_to = qcom_battmgr_battery;
	psy_cfg_supply.num_supplicants = 1;

	battmgr->wq = alloc_ordered_workqueue("qcom-battmgr",
					      WQ_UNBOUND | WQ_MEM_RECLAIM | WQ_FREEZABLE);
	if (!battmgr->wq)
		return -ENOMEM;

	INIT_WORK(&battmgr->enable_work, qcom_battmgr_enable_worker);
	INIT_DELAYED_WORK(&battmgr->state_work, qcom_battmgr_state_worker);
	INIT_WORK(&battmgr->hboost_work, qcom_battmgr_hboost_worker);
	ret = devm_add_action_or_reset(dev, qcom_battmgr_destroy_wq, battmgr);
	if (ret)
		return ret;
	spin_lock_init(&battmgr->resp_lock);
	mutex_init(&battmgr->lock);
	init_completion(&battmgr->ack);

	match = of_match_device(qcom_battmgr_of_variants, dev->parent);
	if (match)
		battmgr->variant = (unsigned long)match->data;
	else
		battmgr->variant = QCOM_BATTMGR_SM8350;

	ret = qcom_battmgr_charge_control_thresholds_init(battmgr);
	if (ret < 0)
		return dev_err_probe(dev, ret,
				     "failed to init battery charge control thresholds\n");

	if (battmgr->variant == QCOM_BATTMGR_SC8280XP ||
	    battmgr->variant == QCOM_BATTMGR_X1E80100) {
		if (battmgr->variant == QCOM_BATTMGR_X1E80100)
			psy_desc = &x1e80100_bat_psy_desc;
		else
			psy_desc = &sc8280xp_bat_psy_desc;

		battmgr->bat_psy = devm_power_supply_register(dev, psy_desc, &psy_cfg);
		if (IS_ERR(battmgr->bat_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->bat_psy),
					     "failed to register battery power supply\n");

		battmgr->ac_psy = devm_power_supply_register(dev, &sc8280xp_ac_psy_desc, &psy_cfg_supply);
		if (IS_ERR(battmgr->ac_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->ac_psy),
					     "failed to register AC power supply\n");

		battmgr->usb_psy = devm_power_supply_register(dev, &sc8280xp_usb_psy_desc, &psy_cfg_supply);
		if (IS_ERR(battmgr->usb_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->usb_psy),
					     "failed to register USB power supply\n");

		battmgr->wls_psy = devm_power_supply_register(dev, &sc8280xp_wls_psy_desc, &psy_cfg_supply);
		if (IS_ERR(battmgr->wls_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->wls_psy),
					     "failed to register wireless charing power supply\n");
	} else {
		struct power_supply_config psy_cfg_usb = psy_cfg_supply;
		struct power_supply_config psy_cfg_wls = psy_cfg_supply;

		battmgr->unit = QCOM_BATTMGR_UNIT_mAh;
		battmgr->usb_psy_desc = sm8350_usb_psy_desc;
		psy_cfg_usb.attr_grp = qcom_battmgr_usb_groups;
		psy_cfg_wls.attr_grp = qcom_battmgr_wls_groups;

		if (battmgr->variant == QCOM_BATTMGR_SM8550)
			psy_desc = &sm8550_bat_psy_desc;
		else
			psy_desc = &sm8350_bat_psy_desc;

		battmgr->bat_psy = devm_power_supply_register(dev, psy_desc, &psy_cfg);
		if (IS_ERR(battmgr->bat_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->bat_psy),
					     "failed to register battery power supply\n");

		battmgr->usb_psy = devm_power_supply_register(dev, &battmgr->usb_psy_desc, &psy_cfg_usb);
		if (IS_ERR(battmgr->usb_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->usb_psy),
					     "failed to register USB power supply\n");

		battmgr->wls_psy = devm_power_supply_register(dev, &sm8350_wls_psy_desc, &psy_cfg_wls);
		if (IS_ERR(battmgr->wls_psy))
			return dev_err_probe(dev, PTR_ERR(battmgr->wls_psy),
					     "failed to register wireless charing power supply\n");
	}

	battmgr->client = devm_pmic_glink_client_alloc(dev, PMIC_GLINK_OWNER_BATTMGR,
						       qcom_battmgr_callback,
						       qcom_battmgr_pdr_notify,
						       battmgr);
	if (IS_ERR(battmgr->client))
		return PTR_ERR(battmgr->client);

	pmic_glink_client_register(battmgr->client);

	return 0;
}

static const struct auxiliary_device_id qcom_battmgr_id_table[] = {
	{ .name = "pmic_glink.power-supply", },
	{},
};
MODULE_DEVICE_TABLE(auxiliary, qcom_battmgr_id_table);

static struct auxiliary_driver qcom_battmgr_driver = {
	.name = "pmic_glink_power_supply",
	.probe = qcom_battmgr_probe,
	.id_table = qcom_battmgr_id_table,
};

module_auxiliary_driver(qcom_battmgr_driver);

MODULE_DESCRIPTION("Qualcomm PMIC GLINK battery manager driver");
MODULE_LICENSE("GPL");
