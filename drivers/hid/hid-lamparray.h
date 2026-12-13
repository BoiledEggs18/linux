/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * HID plugin for LampArray application
 *
 * Copyright (C) 2026 Rong Zhang <i@rong.moe>
 */

#ifndef __HID_LAMPARRAY_H
#define __HID_LAMPARRAY_H

#include <linux/bits.h>
#include <linux/bug.h>
#include <linux/build_bug.h>
#include <linux/compiler.h>
#include <linux/container_of.h>
#include <linux/err.h>
#include <linux/hid.h>
#include <linux/leds.h>
#include <linux/led-class-multicolor.h>
#include <linux/limits.h>
#include <linux/mutex.h>
#include <linux/types.h>
#include <linux/uleds.h>

#include "hidraw.h"
#include "hid-plugin.h"

enum lamp_array_kind {
	LAMP_ARRAY_KIND_KEYBOARD	= 0x01,
	LAMP_ARRAY_KIND_MOUSE		= 0x02,
	LAMP_ARRAY_KIND_GAME_CONTROLLER	= 0x03,
	LAMP_ARRAY_KIND_PERIPHERAL	= 0x04,
	LAMP_ARRAY_KIND_SCENE		= 0x05,
	LAMP_ARRAY_KIND_NOTIFICATION	= 0x06,
	LAMP_ARRAY_KIND_CHASSIS		= 0x07,
	LAMP_ARRAY_KIND_WEARABLE	= 0x08,
	LAMP_ARRAY_KIND_FURNITURE	= 0x09,
	LAMP_ARRAY_KIND_ART		= 0x0a,
	LAMP_ARRAY_KIND_HEADSET		= 0x0b,
	LAMP_ARRAY_KIND_MICROPHONE	= 0x0c,
	LAMP_ARRAY_KIND_SPEAKER		= 0x0d,
	/* Update lamp_array_kind_name when adding new ones! */

	LAMP_ARRAY_KIND_MAX,
};

enum lamp_purpose {
	LAMP_PURPOSE_CONTROL		= BIT(0),
	LAMP_PURPOSE_ACCENT		= BIT(1),
	LAMP_PURPOSE_BRANDING		= BIT(2),
	LAMP_PURPOSE_STATUS		= BIT(3),
	LAMP_PURPOSE_ILLUMINATION	= BIT(4),
	LAMP_PURPOSE_PRESENTATION	= BIT(5),
};

enum lamp_update_flag {
	LAMP_UPDATE_COMPLETE		= 0x01,
};

enum lamparray_quirk_bit {
#define LA_QUIRK_LBIT_ARRAY_ATTRIBUTES	LA_QUIRK_BIT_LAMP_COUNT
	LA_QUIRK_BIT_LAMP_COUNT,
	LA_QUIRK_BIT_LAMP_ARRAY_KIND,
#define LA_QUIRK_HBIT_ARRAY_ATTRIBUTES	LA_QUIRK_BIT_LAMP_ARRAY_KIND

#define LA_QUIRK_LBIT_LAMP_ATTRIBUTES	LA_QUIRK_BIT_RED_LEVEL_COUNT
	LA_QUIRK_BIT_RED_LEVEL_COUNT,
	LA_QUIRK_BIT_GREEN_LEVEL_COUNT,
	LA_QUIRK_BIT_BLUE_LEVEL_COUNT,
	LA_QUIRK_BIT_INTENSITY_LEVEL_COUNT,
	LA_QUIRK_BIT_IS_PROGRAMMABLE,
#define LA_QUIRK_HBIT_LAMP_ATTRIBUTES	LA_QUIRK_BIT_IS_PROGRAMMABLE

	LA_QUIRK_BIT_MULTI_UPDATE,
	LA_QUIRK_BIT_RANGE_UPDATE,
	LA_QUIRK_BIT_ARRAY_CONTROL,

	LA_QUIRK_BIT_MAX,
};

#define LA_QUIRK_FLAG(name) \
	LA_QUIRK_FLAG_##name = BIT(LA_QUIRK_BIT_##name)

#define LA_QUIRK_COMPOSITE(name) \
	LA_QUIRK_COMPOSITE_##name = GENMASK(LA_QUIRK_HBIT_##name, LA_QUIRK_LBIT_##name)

enum lamparray_quirk_flag {
	LA_QUIRK_FLAG(LAMP_COUNT),
	LA_QUIRK_FLAG(LAMP_ARRAY_KIND),
	LA_QUIRK_COMPOSITE(ARRAY_ATTRIBUTES),

	LA_QUIRK_FLAG(RED_LEVEL_COUNT),
	LA_QUIRK_FLAG(GREEN_LEVEL_COUNT),
	LA_QUIRK_FLAG(BLUE_LEVEL_COUNT),
	LA_QUIRK_FLAG(INTENSITY_LEVEL_COUNT),
	LA_QUIRK_FLAG(IS_PROGRAMMABLE),
	LA_QUIRK_COMPOSITE(LAMP_ATTRIBUTES),

	LA_QUIRK_FLAG(MULTI_UPDATE),
	LA_QUIRK_FLAG(RANGE_UPDATE),
	LA_QUIRK_FLAG(ARRAY_CONTROL),
};

#define NR_FLAGS_IN_COMPOSITE(name) (LA_QUIRK_HBIT_##name - LA_QUIRK_LBIT_##name + 1)

#define NR_ARRAY_ATTRIBUTES	NR_FLAGS_IN_COMPOSITE(ARRAY_ATTRIBUTES)
#define NR_LAMP_ATTRIBUTES	NR_FLAGS_IN_COMPOSITE(LAMP_ATTRIBUTES)

/* Layout must match lamparray_quirk_bit. */
union lamparray_attributes {
	struct {
		u32 lamp_count;
		u32 lamp_array_kind;
	};
	u32 array_attributes[NR_ARRAY_ATTRIBUTES];
};

/* Layout must match lamparray_quirk_bit. */
union lamp_attributes {
	struct {
		u32 red_level_count;
		u32 green_level_count;
		u32 blue_level_count;
		u32 intensity_level_count;
		u32 is_programmable;
	};
	u32 lamp_attributes[NR_LAMP_ATTRIBUTES];
};

struct lamparray_quirk {
	const char *manufacturer;
	const char *product;
	unsigned long flags;

	union lamparray_attributes;
	union lamp_attributes; /* Applies to all lamps. */
};

struct lamparray_field_entry {
	struct hid_field *field;
	struct hid_usage *usage;
};

struct lamparray_attributes_mapping {
	/* Lamp Array Attributes Report (GET-only). */
	struct hid_report *report;

	/* Layout must match lamparray_quirk_bit. */
	union {
		struct {
			struct lamparray_field_entry lamp_count;
			struct lamparray_field_entry array_kind;
		};
		struct lamparray_field_entry entries[NR_ARRAY_ATTRIBUTES];
	};
};

struct lamp_attributes_request_mapping {
	/* Lamp Attributes Request Report (SET-only). */
	struct hid_report *report;

	struct lamparray_field_entry lamp_id;
};

struct lamp_attributes_response_mapping {
	/* Lamp Attributes Response Report (GET-only). */
	struct hid_report *report;

	struct lamparray_field_entry lamp_id;

	/* Layout must match lamparray_quirk_bit. */
	union {
		struct {
			struct lamparray_field_entry red_level_count;
			struct lamparray_field_entry green_level_count;
			struct lamparray_field_entry blue_level_count;
			struct lamparray_field_entry intensity_level_count;
			struct lamparray_field_entry is_programmable;
		};
		struct lamparray_field_entry entries[NR_LAMP_ATTRIBUTES];
	};
};

#define MAX_MULTI_UPDATE_SLOTS 8

struct lamp_multi_update_id {
	struct hid_field *field;
	struct hid_usage *ids[MAX_MULTI_UPDATE_SLOTS];

	u8 nr_ids;
};

struct lamp_update_slot {
	struct hid_field *field;

	struct hid_usage *r;
	struct hid_usage *g;
	struct hid_usage *b;
	struct hid_usage *intensity;
};

struct lamp_range_update_id {
	struct hid_field *field;
	struct hid_usage *start;
	struct hid_usage *end;
};

struct lamp_multi_update_mapping {
	/* Lamp Multi Update Report (SET-only). */
	struct hid_report *report;

	struct lamparray_field_entry lamp_count;
	struct lamparray_field_entry lamp_update_flags;
	struct lamp_multi_update_id lamp_id;
	struct lamp_update_slot slots[MAX_MULTI_UPDATE_SLOTS];

	u8 nr_slots;
};

struct lamp_range_update_mapping {
	/* Lamp Range Update Report (SET-only). */
	struct hid_report *report;

	struct lamparray_field_entry lamp_update_flags;
	struct lamp_range_update_id lamp_id;
	struct lamp_update_slot slot;
};

struct lamparray_control_mapping {
	/* Lamp Array Control Report (SET-only). */
	struct hid_report *report;

	struct lamparray_field_entry autonomous_mode;
};

enum lamparray_state {
	LA_STATE_SOFTWARE,
	LA_STATE_HOLD,
	LA_STATE_AUTONOMOUS,
	LA_STATE_SHUTDOWN,
};

#define MAX_LAMP_COUNT U16_MAX

struct la_lamp {
	struct led_classdev_mc mc_cdev;
	struct mc_subled subleds[3];
	char name[LED_MAX_NAME_SIZE];

	u16 idx;
	bool changed;
	bool aggregated;

	struct lamparray_device *ldev;

	union lamp_attributes;

	u32 r, g, b, intensity; /* Last effective channel values. */
};

struct hid_lamparray {
	struct list_head devices;
	struct hid_device *hdev;

	struct lamparray_quirk quirk;

#ifdef CONFIG_HIDRAW_SNOOP
	struct hidraw_snoop_ops hidraw_snoop_ops;
#endif

	struct hid_plugin_lamparray *plugin;
};

struct lamparray_device {
	struct list_head node;
	struct hid_lamparray *parent;
	int collection_idx;

	struct hid_device *hdev;

	/* Informative reports. */
	struct lamparray_attributes_mapping attributes_mapping;
	struct lamp_attributes_request_mapping attributes_request_mapping;
	struct lamp_attributes_response_mapping attributes_response_mapping;

	/* Runtime reports. */
	struct lamp_multi_update_mapping multi_update_mapping;
	struct lamp_range_update_mapping range_update_mapping;
	struct lamparray_control_mapping control_mapping;
	enum lamparray_state state;
	bool autonomous; /* Hidraw autonomous state. */

	/*
	 * Protects runtime reports and state above, as well as lamps' last
	 * effective channel values.
	 */
	struct mutex report_mutex;

	struct la_lamp *lamps;
	struct la_lamp *aggregation;

	int ida;
	union lamparray_attributes;

#ifdef CONFIG_HIDRAW_SNOOP
	struct mutex holder_mutex; /* Serialize holder tracking. */
	struct list_head holders;
#endif

	bool initialized;
};

#define la_fmt(fmt) "lamparray%d: " fmt

#define la_err(ldev, fmt, ...)								\
	hid_err((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_notice(ldev, fmt, ...)							\
	hid_notice((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_warn(ldev, fmt, ...)								\
	hid_warn((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_info(ldev, fmt, ...)								\
	hid_info((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_dbg(ldev, fmt, ...)								\
	hid_dbg((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)

#define la_err_once(ldev, fmt, ...)							\
	hid_err_once((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_notice_once(ldev, fmt, ...)							\
	hid_notice_once((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_warn_once(ldev, fmt, ...)							\
	hid_warn_once((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_info_once(ldev, fmt, ...)							\
	hid_info_once((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_dbg_once(ldev, fmt, ...)							\
	hid_dbg_once((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)

#define la_err_ratelimited(ldev, fmt, ...)						\
	hid_err_ratelimited((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_notice_ratelimited(ldev, fmt, ...)						\
	hid_notice_ratelimited((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_warn_ratelimited(ldev, fmt, ...)						\
	hid_warn_ratelimited((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_info_ratelimited(ldev, fmt, ...)						\
	hid_info_ratelimited((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)
#define la_dbg_ratelimited(ldev, fmt, ...)						\
	hid_dbg_ratelimited((ldev)->hdev, la_fmt(fmt), (ldev)->ida, ##__VA_ARGS__)

struct hid_plugin_lamparray {
	struct hid_plugin hp;
	void (*feature_mapping)(struct hid_device *hdev, struct hid_lamparray *la,
				struct hid_field *field, struct hid_usage *usage);
	int (*configured)(struct hid_device *hdev, struct hid_lamparray *la);
};

static inline struct hid_lamparray *hid_plugin_to_lamparray(struct hid_device *hdev)
{
	return hid_plugin_to_priv(hdev, HID_PLUGIN_LAMPARRAY);
}

static inline struct hid_lamparray *hid_lamparray_connect(struct hid_device *hdev)
{
	return hid_plugin_connect(hdev, HID_PLUGIN_LAMPARRAY);
}

static inline void hid_lamparray_disconnect(struct hid_device *hdev)
{
	hid_plugin_disconnect(hdev, HID_PLUGIN_LAMPARRAY);
}

static inline void hid_lamparray_feature_mapping(struct hid_device *hdev, struct hid_field *field,
						 struct hid_usage *usage)
{
	struct hid_report *report = field->report;
	struct hid_lamparray *la;

	if (report->application != HID_LAI_LAMP_ARRAY)
		return;

	la = hid_plugin_to_lamparray(hdev);
	if (unlikely(!la))
		la = hid_lamparray_connect(hdev);
	if (IS_ERR(la))
		return;

	la->plugin->feature_mapping(hdev, la, field, usage);
}

static inline int hid_lamparray_configured(struct hid_device *hdev)
{
	struct hid_lamparray *la = hid_plugin_to_lamparray(hdev);
	int ret;

	if (IS_ERR_OR_NULL(la))
		return la ? PTR_ERR(la) : -ENOENT;

	ret = la->plugin->configured(hdev, la);
	if (ret < 0)
		hid_lamparray_disconnect(hdev);

	return ret;
}

static inline int hid_lamparray_scan(struct hid_device *hdev)
{
	struct hid_report_enum *rep_enum;
	struct hid_report *rep;
	struct hid_usage *usage;
	int i, j;

	rep_enum = &hdev->report_enum[HID_FEATURE_REPORT];
	list_for_each_entry(rep, &rep_enum->report_list, list)
		for (i = 0; i < rep->maxfield; i++) {
			/* Ignore if report count is out of bounds. */
			if (rep->field[i]->report_count < 1)
				continue;

			for (j = 0; j < rep->field[i]->maxusage; j++) {
				usage = &rep->field[i]->usage[j];

				hid_lamparray_feature_mapping(hdev, rep->field[i], usage);
			}
		}
	return hid_lamparray_configured(hdev);
}

#endif /* __HID_LAMPARRAY_H */
