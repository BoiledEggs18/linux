// SPDX-License-Identifier: GPL-2.0+
/*
 * HID plugin for LampArray application
 *
 * Copyright (C) 2026 Rong Zhang <i@rong.moe>
 */

#include <linux/array_size.h>
#include <linux/bitmap.h>
#include <linux/bitops.h>
#include <linux/cleanup.h>
#include <linux/device.h>
#include <linux/find.h>
#include <linux/idr.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/lockdep.h>
#include <linux/math.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/usb.h>

#include "hid-ids.h"
#include "hid-lamparray.h"
#include "usbhid/usbhid.h"

static char *lamparray_quirks;

module_param(lamparray_quirks, charp, 0444);
MODULE_PARM_DESC(lamparray_quirks, "Add new or override existing LampArray quirks, separated by ';'.");

static DEFINE_IDA(la_ida);

static const char * const lamp_array_kind_name[LAMP_ARRAY_KIND_MAX] = {
	[LAMP_ARRAY_KIND_KEYBOARD]		= "keyboard",
	[LAMP_ARRAY_KIND_MOUSE]			= "mouse",
	[LAMP_ARRAY_KIND_GAME_CONTROLLER]	= "game_controller",
	[LAMP_ARRAY_KIND_PERIPHERAL]		= "peripheral",
	[LAMP_ARRAY_KIND_SCENE]			= "scene",
	[LAMP_ARRAY_KIND_NOTIFICATION]		= "notification",
	[LAMP_ARRAY_KIND_CHASSIS]		= "chassis",
	[LAMP_ARRAY_KIND_WEARABLE]		= "wearable",
	[LAMP_ARRAY_KIND_FURNITURE]		= "furniture",
	[LAMP_ARRAY_KIND_ART]			= "art",
	[LAMP_ARRAY_KIND_HEADSET]		= "headset",
	[LAMP_ARRAY_KIND_MICROPHONE]		= "microphone",
	[LAMP_ARRAY_KIND_SPEAKER]		= "speaker",
};

#define __for_each_set_bit_in_composite(name, bit, flags)					\
	for ((bit) = 0;										\
	     (bit) = (find_next_bit(&(flags),							\
				    LA_QUIRK_HBIT_##name + 1,					\
				    ((bit) + LA_QUIRK_LBIT_##name)) - LA_QUIRK_LBIT_##name),	\
	     (bit) < NR_FLAGS_IN_COMPOSITE(name);						\
	     (bit)++)

#define for_each_array_attribute_in_quirk(bit, flags) \
	__for_each_set_bit_in_composite(ARRAY_ATTRIBUTES, bit, flags)

#define for_each_lamp_attribute_in_quirk(bit, flags) \
	__for_each_set_bit_in_composite(LAMP_ATTRIBUTES, bit, flags)

#define LA_QUIRK_NAME(name) \
	[LA_QUIRK_BIT_##name] = #name

static const char *lamparray_quirk_names[LA_QUIRK_BIT_MAX] = {
	LA_QUIRK_NAME(LAMP_COUNT),
	LA_QUIRK_NAME(LAMP_ARRAY_KIND),

	LA_QUIRK_NAME(RED_LEVEL_COUNT),
	LA_QUIRK_NAME(GREEN_LEVEL_COUNT),
	LA_QUIRK_NAME(BLUE_LEVEL_COUNT),
	LA_QUIRK_NAME(INTENSITY_LEVEL_COUNT),
	LA_QUIRK_NAME(IS_PROGRAMMABLE),

	LA_QUIRK_NAME(MULTI_UPDATE),
	LA_QUIRK_NAME(RANGE_UPDATE),
	LA_QUIRK_NAME(ARRAY_CONTROL),
};

static inline unsigned long quirk_name_to_flag(const char *name)
{
	int i;

	for (i = 0; i < LA_QUIRK_BIT_MAX; i++) {
		if (lamparray_quirk_names[i] && !strcasecmp(name, lamparray_quirk_names[i]))
			return BIT(i);
	}

	return 0;
}

static inline bool match_quirk_composite(unsigned long flags, enum lamparray_quirk_flag comp)
{
	return (flags & comp) == comp;
}

/* ================== Feature mapping ================== */

static int lamparray_collect_record(struct lamparray_device *ldev, void **record, void *unique,
				    const char *desc, u32 usage, bool quiet)
{
	struct hid_device *hdev = ldev->hdev;

	if (likely(!*record || *record == unique)) {
		*record = unique;
		return 0;
	}

	/* ldev->ida hasn't been allocated this early. */
	if (!quiet)
		hid_warn(hdev, "Ignoring duplicated %s for Lamp Array usage %u\n", desc, usage);

	return -EEXIST;
}

static int lamparray_collect_report(struct lamparray_device *ldev, struct hid_report **record,
				    struct hid_field *field)
{
	if (!field->report)
		return -EINVAL;

	return lamparray_collect_record(ldev, (void **)record, field->report,
					"report", field->logical, false);
}

static int lamparray_collect_field(struct lamparray_device *ldev, struct hid_field **record,
				   struct hid_field *field, struct hid_usage *usage, bool quiet)
{
	return lamparray_collect_record(ldev, (void **)record, field, "field", usage->hid, quiet);
}

static int lamparray_collect_usage(struct lamparray_device *ldev, struct hid_usage **record,
				   struct hid_usage *usage, bool quiet)
{
	return lamparray_collect_record(ldev, (void **)record, usage, "usage", usage->hid, quiet);
}

static int lamparray_collect_field_entry(struct lamparray_device *ldev,
					 struct lamparray_field_entry *entry,
					 struct hid_field *field, struct hid_usage *usage)
{
	return lamparray_collect_field(ldev, &entry->field, field, usage, false) ?:
	       lamparray_collect_usage(ldev, &entry->usage, usage, false);
}

static int lamparray_attributes_mapping(struct lamparray_device *ldev,
					struct hid_field *field, struct hid_usage *usage)
{
	struct lamparray_attributes_mapping *mapping = &ldev->attributes_mapping;
	struct lamparray_field_entry *entry;

	switch (usage->hid) {
	case HID_LAI_LAMP_COUNT:
		entry = &mapping->lamp_count;
		break;
	case HID_LAI_LAMP_ARRAY_KIND:
		entry = &mapping->array_kind;
		break;
	default:
		return 0; /* Don't care. */
	}

	return lamparray_collect_report(ldev, &mapping->report, field) ?:
	       lamparray_collect_field_entry(ldev, entry, field, usage);
}

static int lamp_attributes_request_mapping(struct lamparray_device *ldev,
					   struct hid_field *field, struct hid_usage *usage)
{
	struct lamp_attributes_request_mapping *mapping = &ldev->attributes_request_mapping;
	struct lamparray_field_entry *entry;

	switch (usage->hid) {
	case HID_LAI_LAMP_ID:
		entry = &mapping->lamp_id;
		break;
	default:
		return 0; /* Don't care. */
	}

	return lamparray_collect_report(ldev, &mapping->report, field) ?:
	       lamparray_collect_field_entry(ldev, entry, field, usage);
}

static int lamp_attributes_response_mapping(struct lamparray_device *ldev,
					    struct hid_field *field, struct hid_usage *usage)
{
	struct lamp_attributes_response_mapping *mapping = &ldev->attributes_response_mapping;
	struct lamparray_field_entry *entry;

	switch (usage->hid) {
	case HID_LAI_LAMP_ID:
		entry = &mapping->lamp_id;
		break;
	case HID_LAI_RED_LEVEL_COUNT:
		entry = &mapping->red_level_count;
		break;
	case HID_LAI_GREEN_LEVEL_COUNT:
		entry = &mapping->green_level_count;
		break;
	case HID_LAI_BLUE_LEVEL_COUNT:
		entry = &mapping->blue_level_count;
		break;
	case HID_LAI_INTENSITY_LEVEL_COUNT:
		entry = &mapping->intensity_level_count;
		break;
	case HID_LAI_IS_PROGRAMMABLE:
		entry = &mapping->is_programmable;
		break;
	default:
		return 0; /* Don't care. */
	}

	return lamparray_collect_report(ldev, &mapping->report, field) ?:
	       lamparray_collect_field_entry(ldev, entry, field, usage);
}

static int lamparray_collect_update_id(struct lamparray_device *ldev,
				       struct lamp_multi_update_id *id, struct hid_field *field,
				       struct hid_usage *usage)
{
	int ret;
	
	if (id->nr_ids >= MAX_MULTI_UPDATE_SLOTS)
		return -EOVERFLOW;

	ret = lamparray_collect_field(ldev, &id->field, field, usage, false);
	if (ret)
		return ret;

	ret = lamparray_collect_usage(ldev, &id->ids[id->nr_ids], usage, false);
	if (ret)
		return ret;

	id->nr_ids++;
	return 0;
}

static int lamparray_collect_update_slot(struct lamparray_device *ldev,
					 struct lamp_update_slot *slot, struct hid_field *field,
					 struct hid_usage *usage, bool quiet)
{
	struct hid_usage **record;

	switch (usage->hid) {
	case HID_LAI_RED_UPDATE_CHANNEL:
		record = &slot->r;
		break;
	case HID_LAI_GREEN_UPDATE_CHANNEL:
		record = &slot->g;
		break;
	case HID_LAI_BLUE_UPDATE_CHANNEL:
		record = &slot->b;
		break;
	case HID_LAI_INTENSITY_UPDATE_CHANNEL:
		record = &slot->intensity;
		break;
	default:
		return 0; /* Don't care. */
	}

	return lamparray_collect_field(ldev, &slot->field, field, usage, quiet) ?:
	       lamparray_collect_usage(ldev, record, usage, quiet);
}

static int lamp_multi_update_mapping(struct lamparray_device *ldev,
				     struct hid_field *field, struct hid_usage *usage)
{
	struct lamp_multi_update_mapping *mapping = &ldev->multi_update_mapping;
	struct lamp_update_slot *slots = NULL;
	struct lamparray_field_entry *entry = NULL;
	struct lamp_multi_update_id *id = NULL;
	int ret, i;

	switch (usage->hid) {
	case HID_LAI_LAMP_COUNT:
		entry = &mapping->lamp_count;
		break;
	case HID_LAI_LAMP_UPDATE_FLAGS:
		entry = &mapping->lamp_update_flags;
		break;
	case HID_LAI_LAMP_ID:
		id = &mapping->lamp_id;
		break;
	case HID_LAI_RED_UPDATE_CHANNEL:
	case HID_LAI_GREEN_UPDATE_CHANNEL:
	case HID_LAI_BLUE_UPDATE_CHANNEL:
	case HID_LAI_INTENSITY_UPDATE_CHANNEL:
		slots = mapping->slots;
		break;
	default:
		return 0; /* Don't care. */
	}

	ret = lamparray_collect_report(ldev, &mapping->report, field);
	if (ret)
		return ret;

	if (entry)
		return lamparray_collect_field_entry(ldev, entry, field, usage);

	if (id)
		return lamparray_collect_update_id(ldev, id, field, usage);

	for (i = 0; i < MAX_MULTI_UPDATE_SLOTS; i++) {
		ret = lamparray_collect_update_slot(ldev, &slots[i], field, usage, true);
		if (ret == -EEXIST)
			continue;
		if (ret)
			return ret;

		if (mapping->nr_slots <= i)
			mapping->nr_slots = i + 1;

		return 0;
	}

	return -EOVERFLOW;
}

static int lamp_range_update_mapping(struct lamparray_device *ldev,
				     struct hid_field *field, struct hid_usage *usage)
{
	struct lamp_range_update_mapping *mapping = &ldev->range_update_mapping;
	struct lamp_update_slot *slot = NULL;
	struct lamparray_field_entry *entry = NULL;
	struct hid_usage **id_record = NULL;
	int ret;

	switch (usage->hid) {
	case HID_LAI_LAMP_ID_START:
		id_record = &mapping->lamp_id.start;
		break;
	case HID_LAI_LAMP_ID_END:
		id_record = &mapping->lamp_id.end;
		break;
	case HID_LAI_LAMP_UPDATE_FLAGS:
		entry = &mapping->lamp_update_flags;
		break;
	case HID_LAI_RED_UPDATE_CHANNEL:
	case HID_LAI_GREEN_UPDATE_CHANNEL:
	case HID_LAI_BLUE_UPDATE_CHANNEL:
	case HID_LAI_INTENSITY_UPDATE_CHANNEL:
		slot = &mapping->slot;
		break;
	default:
		return 0; /* Don't care. */
	}

	ret = lamparray_collect_report(ldev, &mapping->report, field);
	if (ret)
		return ret;

	if (entry)
		return lamparray_collect_field_entry(ldev, entry, field, usage);

	if (slot)
		return lamparray_collect_update_slot(ldev, slot, field, usage, false);

	return lamparray_collect_field(ldev, &mapping->lamp_id.field, field, usage, false) ?:
	       lamparray_collect_usage(ldev, id_record, usage, false);
}

static int lamparray_control_mapping(struct lamparray_device *ldev,
				     struct hid_field *field, struct hid_usage *usage)
{
	struct lamparray_control_mapping *mapping = &ldev->control_mapping;
	struct lamparray_field_entry *entry;

	switch (usage->hid) {
	case HID_LAI_AUTONOMOUS_MODE:
		entry = &mapping->autonomous_mode;
		break;
	default:
		return 0; /* Don't care. */
	}

	return lamparray_collect_report(ldev, &mapping->report, field) ?:
	       lamparray_collect_field_entry(ldev, entry, field, usage);
}

static struct lamparray_device *lamparray_create_device(struct hid_lamparray *la, int idx)
{
	struct lamparray_device *ldev;

	ldev = kzalloc_obj(*ldev);
	if (!ldev)
		return NULL;

	ldev->hdev = la->hdev;
	ldev->parent = la;
	ldev->collection_idx = idx;
	list_add_tail(&ldev->node, &la->devices);

	hid_dbg(la->hdev, "lamparray_device collection index: %d\n", idx);

	return ldev;
}

static struct lamparray_device *lamparray_find_device(struct hid_lamparray *la, int idx)
{
	struct lamparray_device *ldev;

	list_for_each_entry(ldev, &la->devices, node) {
		if (ldev->collection_idx == idx)
			return ldev;
	}

	return NULL;
}

static int lamparray_get_collection_idx(struct hid_device *hdev, struct hid_usage *usage)
{
	int idx;

	idx = usage->collection_index;

	while (idx >= 0) {
		if (hdev->collection[idx].type == HID_COLLECTION_APPLICATION)
			return idx;
		idx = hdev->collection[idx].parent_idx;
	}

	return -ENOENT;
}

static void __hid_lamparray_feature_mapping(struct hid_device *hdev, struct hid_lamparray *la,
					    struct hid_field *field, struct hid_usage *usage)
{
	struct lamparray_device *ldev;
	int idx;

	if (!field || !usage)
		return;

	idx = lamparray_get_collection_idx(hdev, usage);
	if (idx < 0)
		return;

	ldev = lamparray_find_device(la, idx);
	if (!ldev) {
		ldev = lamparray_create_device(la, idx);
		if (!ldev)
			return;
	}

	switch (field->logical) {
	case HID_LAI_LAMP_ARRAY_ATTRIBUTES_REPORT:
		lamparray_attributes_mapping(ldev, field, usage);
		break;
	case HID_LAI_LAMP_ATTRIBUTES_REQUEST_REPORT:
		lamp_attributes_request_mapping(ldev, field, usage);
		break;
	case HID_LAI_LAMP_ATTRIBUTES_RESPONSE_REPORT:
		lamp_attributes_response_mapping(ldev, field, usage);
		break;
	case HID_LAI_LAMP_MULTI_UPDATE_REPORT:
		lamp_multi_update_mapping(ldev, field, usage);
		break;
	case HID_LAI_LAMP_RANGE_UPDATE_REPORT:
		lamp_range_update_mapping(ldev, field, usage);
		break;
	case HID_LAI_LAMP_ARRAY_CONTROL_REPORT:
		lamparray_control_mapping(ldev, field, usage);
		break;
	}
}

static inline int lamparray_set_field_entry(struct lamparray_field_entry *entry, u32 val)
{
	if (!entry->field || !entry->usage)
		return -ENOENT;

	return hid_set_field(entry->field, entry->usage->usage_index, val) ? -EPROTO : 0;
}

static bool lamparray_slot_is_valid(struct lamp_update_slot *slot)
{
	return slot->field && slot->r && slot->g && slot->b && slot->intensity;
}

static int lamparray_check_multi_update_mapping(struct lamparray_device *ldev)
{
	struct lamp_multi_update_mapping *mapping = &ldev->multi_update_mapping;
	int i;

	if (!mapping->report)
		return -ENOENT;

	for (i = 0; i < mapping->nr_slots; i++) {
		if (!lamparray_slot_is_valid(&mapping->slots[i])) {
			/* Discard this and subsequent slots. */
			mapping->nr_slots = i;
			break;
		}
	}

	/* From now on we don't use nr_ids anymore. */
	mapping->nr_slots = min(mapping->lamp_id.nr_ids, mapping->nr_slots);

	if (!mapping->nr_slots) {
		la_warn(ldev, "Lamp Multi Update Report has no valid slot, ignoring\n");
		mapping->report = NULL;
		return -EPROTO;
	}

	return 0;
}

static int lamparray_check_range_update_mapping(struct lamparray_device *ldev)
{
	struct lamp_range_update_mapping *mapping = &ldev->range_update_mapping;
	struct lamp_range_update_id *lamp_id = &mapping->lamp_id;

	if (!mapping->report)
		return -ENOENT;

	if (!lamp_id->field || !lamp_id->start || !lamp_id->end ||
	    !lamparray_slot_is_valid(&mapping->slot)) {
		la_warn(ldev, "Lamp Range Update Report has no valid range or slot, ignoring\n");
		mapping->report = NULL;
		return -EPROTO;
	}

	return 0;
}

static int lamparray_check_update_mapping(struct lamparray_device *ldev)
{
	int multi_ret = lamparray_check_multi_update_mapping(ldev);
	int range_ret = lamparray_check_range_update_mapping(ldev);

	if (!multi_ret || !range_ret)
		return 0;

	la_err(ldev, "No functional Lamp Update Report found\n");
	return multi_ret;
}

static int lamparray_check_report(struct lamparray_device *ldev, const char *desc,
				  struct hid_report **record,
				  struct lamparray_field_entry *required_entry,
				  enum lamparray_quirk_flag quirk, bool mandatory)
{
	bool ignore = match_quirk_composite(ldev->parent->quirk.flags, quirk);
	const char *reason = NULL;

	/* All reports have a common prefix "Lamp". */

	if (ignore) {
		*record = NULL;

		if (mandatory)
			la_info(ldev, "Providing report from quirk: Lamp %s\n", desc);
		else
			la_info(ldev, "Ignoring report due to quirk: Lamp %s\n", desc);

		return 0;
	}

	if (!*record) {
		reason = "missing";
	} else if (required_entry && !(required_entry->field || required_entry->usage)) {
		*record = NULL;
		reason = "bogus";
	}

	if (reason) {
		if (mandatory) {
			la_err(ldev, "Mandatory report is %s: Lamp %s\n", reason, desc);
			return -ENOENT;
		}

		la_notice(ldev, "Optional report is %s: Lamp %s\n", reason, desc);
		return 0;
	}

	return 0;
}

static int lamparray_check_reports(struct lamparray_device *ldev)
{
	return lamparray_check_report(ldev, "Array Attributes", &ldev->attributes_mapping.report,
				      &ldev->attributes_mapping.lamp_count,
				      LA_QUIRK_COMPOSITE_ARRAY_ATTRIBUTES, true) ?:
	       lamparray_check_report(ldev, "Attributes Request", &ldev->attributes_request_mapping.report,
				      &ldev->attributes_request_mapping.lamp_id,
				      LA_QUIRK_COMPOSITE_LAMP_ATTRIBUTES, false) ?:
	       lamparray_check_report(ldev, "Attributes Response", &ldev->attributes_response_mapping.report,
				      &ldev->attributes_response_mapping.lamp_id,
				      LA_QUIRK_COMPOSITE_LAMP_ATTRIBUTES, true) ?:
	       lamparray_check_report(ldev, "Multi Update", &ldev->multi_update_mapping.report,
				      &ldev->multi_update_mapping.lamp_count,
				      LA_QUIRK_FLAG_MULTI_UPDATE, false) ?:
	       lamparray_check_report(ldev, "Range Update", &ldev->range_update_mapping.report,
				      NULL, LA_QUIRK_FLAG_RANGE_UPDATE, false) ?:
	       lamparray_check_report(ldev, "Array Control", &ldev->control_mapping.report,
				      &ldev->control_mapping.autonomous_mode,
				      LA_QUIRK_FLAG_ARRAY_CONTROL, false) ?:
	       lamparray_check_update_mapping(ldev);
}

/* ================== Informative reports ================== */

static int lamparray_extract_usage(struct lamparray_device *ldev, struct hid_field *field,
				   struct hid_usage *usage, const u8 *buf, u32 *val)
{
	if (!field || !usage)
		return -ENOENT;

	*val = hid_field_extract(ldev->hdev, buf,
				 field->report_offset + usage->usage_index * field->report_size,
				 field->report_size);

	return 0;
}

static int lamparray_extract_field_entry(struct lamparray_device *ldev,
					 struct lamparray_field_entry *entry,
					 const u8 *buf, u32 *val)
{
	return lamparray_extract_usage(ldev, entry->field, entry->usage, buf, val);
}

/*
 * Read a feature report synchronously, requesting exactly its length.
 *
 * hid_hw_request(GET_REPORT) rounds IN transfers up to the endpoint's max
 * packet size. Some devices (Acer PT14-52T keyboard) stall any wLength that
 * isn't the exact report size, so use a raw request instead.
 */
static int lamparray_get_feature_report(struct lamparray_device *ldev,
					struct hid_report *report, u8 **bufp)
{
	int len = hid_report_len(report) + !report->id;
	u8 *buf __free(kfree) = kzalloc(len, GFP_KERNEL);
	int ret;

	if (!buf)
		return -ENOMEM;

	/* Byte 0 is the report number. Report data starts at byte 1. */
	buf[0] = report->id;

	ret = hid_hw_raw_request(ldev->hdev, report->id, buf, len,
				 HID_FEATURE_REPORT, HID_REQ_GET_REPORT);
	if (ret < 0)
		return ret;
	if (ret < len)
		return -EPROTO;	/* throw away a short read, could be too strict on some devices */

	*bufp = no_free_ptr(buf);
	return 0;
}

static int lamparray_get_array_attributes_report(struct lamparray_device *ldev)
{
	struct lamparray_attributes_mapping *mapping = &ldev->attributes_mapping;
	unsigned long flags = ldev->parent->quirk.flags;
	int i, ret;
	u8 *buf __free(kfree) = NULL;

	for_each_array_attribute_in_quirk(i, flags) {
		ldev->array_attributes[i] = ldev->parent->quirk.array_attributes[i];
		la_dbg(ldev, "Overriding Lamp Array Attributes[%d] with %u due to quirk\n",
		       i, ldev->array_attributes[i]);
	}

	if (match_quirk_composite(flags, LA_QUIRK_COMPOSITE_ARRAY_ATTRIBUTES))
		return 0;

	ret = lamparray_get_feature_report(ldev, mapping->report, &buf);
	if (ret)
		return ret;

	flags = LA_QUIRK_COMPOSITE_ARRAY_ATTRIBUTES & ~flags; /* Remaining usages. */

	/* Missing usages defaults to 0. */
	for_each_array_attribute_in_quirk(i, flags)
		lamparray_extract_field_entry(ldev, &mapping->entries[i], buf + 1,
						      &ldev->array_attributes[i]);

	return 0;
}

static int lamparray_parse_array_attributes(struct lamparray_device *ldev)
{
	int ret;

	ret = lamparray_get_array_attributes_report(ldev);
	if (ret)
		return ret;

	la_dbg(ldev, "Lamp Array Attributes: count=%u, kind=%u\n",
	       ldev->lamp_count, ldev->lamp_array_kind);

	if (ldev->lamp_count <= 0 || ldev->lamp_count >= MAX_LAMP_COUNT) {
		la_err(ldev, "Invalid Lamp Count: %u\n", ldev->lamp_count);
		return -EINVAL;
	}

	return 0;
}

static int lamparray_set_attributes_request_report(struct lamparray_device *ldev, u32 idx)
{
	struct lamp_attributes_request_mapping *mapping = &ldev->attributes_request_mapping;
	struct hid_device *hdev = ldev->hdev;

	if (idx >= ldev->lamp_count)
		return -EINVAL;

	/* Errors are non-fatal, we can work around this. */
	if (lamparray_set_field_entry(&mapping->lamp_id, idx))
		return 0;

	hid_hw_request(hdev, mapping->report, HID_REQ_SET_REPORT);
	hid_hw_wait(hdev);
	return 0;
}

static int lamparray_get_attributes_response_report(struct lamparray_device *ldev,
						    struct la_lamp *lamps,
						    struct la_lamp **lampp)
{
	struct lamp_attributes_response_mapping *mapping = &ldev->attributes_response_mapping;
	unsigned long flags = ldev->parent->quirk.flags;
	struct la_lamp *lamp;
	u32 idx;
	int i, ret;
	u8 *buf __free(kfree) = NULL;

	ret = lamparray_get_feature_report(ldev, mapping->report, &buf);
	if (ret)
		return ret;

	if (lamparray_extract_field_entry(ldev, &mapping->lamp_id, buf + 1, &idx)) {
		la_err(ldev, "Failed to extract Lamp Id from response\n");
		return -EINVAL;
	}

	if (idx >= ldev->lamp_count) {
		la_err(ldev, "Got response for Lamp #%u, but the Lamp Array has only %u lamps\n",
		       idx, ldev->lamp_count);
		return -EOVERFLOW;
	}

	lamp = &lamps[idx];

	/* Remaining usages. */
	flags = LA_QUIRK_COMPOSITE_LAMP_ATTRIBUTES & ~ldev->parent->quirk.flags;
	/* Missing usages defaults to 0. */
	for_each_lamp_attribute_in_quirk(i, flags)
		lamparray_extract_field_entry(ldev, &mapping->entries[i], buf + 1,
						      &lamp->lamp_attributes[i]);

	*lampp = lamp;
	return 0;
}

static int lamparray_parse_lamps_attributes(struct lamparray_device *ldev)
{
	struct la_lamp *lamps __free(kvfree) = kvzalloc_objs(*ldev->lamps, ldev->lamp_count);
	unsigned long *collected_lamps __free(bitmap) =
		bitmap_zalloc(ldev->lamp_count, GFP_KERNEL);
	bool override = false, diff = false;
	struct la_lamp *lamp, *ref_lamp = NULL;
	struct la_lamp quirk_lamp = {};
	int ret, i;
	u32 idx;

	if (!lamps || !collected_lamps)
		return -ENOMEM;

	for_each_lamp_attribute_in_quirk(i, ldev->parent->quirk.flags) {
		quirk_lamp.lamp_attributes[i] = ldev->parent->quirk.lamp_attributes[i];
		override = true;
		la_dbg(ldev, "Overriding Lamp Attributes[%d] with %u due to quirk\n",
		       i, quirk_lamp.lamp_attributes[i]);
	}

	for (idx = 0; idx < ldev->lamp_count; idx++) {
		lamp = &lamps[idx];

		lamp->ldev = ldev;
		lamp->idx = idx;

		if (!override)
			continue;

		memcpy(lamp->lamp_attributes, quirk_lamp.lamp_attributes,
			sizeof(lamp->lamp_attributes));
	}

	if (match_quirk_composite(ldev->parent->quirk.flags, LA_QUIRK_COMPOSITE_LAMP_ATTRIBUTES))
		goto collected;

	/*
	 * The Lamp Id usage in Lamp Attributes Response Report is self-
	 * increment and wraparound. Each Lamp Attributes Response Report
	 * returns the attributes of the current Lamp Id, and increment it
	 * afterward. When it reaches Lamp Count, it wraps to 0.
	 *
	 * Lamp Attributes Request Report can be used to reset the Lamp Id to a
	 * desired index, so it's sufficient to set 0 once.
	 *
	 * ==> Lamp Attributes Request Report  (i = 0)
	 * <== Lamp Attributes Response Report (i++)	[i <  LampCount]
	 * ...						[i <  LampCount]
	 * <== Lamp Attributes Response Report (i++)	[i == LampCount, wrap]
	 * <== Lamp Attributes Response Report (0)	[i == 0]
	 * ...
	 */
	ret = lamparray_set_attributes_request_report(ldev, 0);
	if (ret)
		return ret;

	for (idx = 0; idx < ldev->lamp_count; idx++) {
		ret = lamparray_get_attributes_response_report(ldev, lamps, &lamp);
		if (ret)
			return ret;

		__set_bit(lamp->idx, collected_lamps);

		la_dbg(ldev, "Lamp #%u Attributes: r=%u, g=%u, b=%u, i=%u, programmable=%u\n",
		       lamp->idx,
		       lamp->red_level_count, lamp->green_level_count, lamp->blue_level_count,
		       lamp->intensity_level_count, lamp->is_programmable);

		/* The LED core can't handle large brightness. */
		if (lamp->intensity_level_count > INT_MAX)
			return -ERANGE;

		if (idx == 0)
			ref_lamp = lamp;
		else if (!diff && memcmp(&lamps[idx].lamp_attributes, &ref_lamp->lamp_attributes,
					 sizeof(ref_lamp->lamp_attributes)))
			diff = true;
	}

	if (!bitmap_full(collected_lamps, ldev->lamp_count)) {
		bitmap_complement(collected_lamps, collected_lamps, ldev->lamp_count);
		la_err(ldev, "Missing Lamp #%*pbl Attributes, bogus response or Lamp Count?\n",
		       ldev->lamp_count, collected_lamps);
		return -EPROTO;
	}

collected:
	if (diff) {
		la_info(ldev, "Lamp Attributes mismatches, not creating LED aggregation\n");
	} else if (ldev->lamp_count > 1 && ref_lamp) {
		ldev->aggregation = kzalloc_obj(*ldev->aggregation);
		if (!ldev->aggregation)
			return -ENOMEM;

		ldev->aggregation->ldev = ldev;
		ldev->aggregation->aggregated = true;

		memcpy(ldev->aggregation->lamp_attributes, &ref_lamp->lamp_attributes,
		       sizeof(ldev->aggregation->lamp_attributes));
	}

	ldev->lamps = no_free_ptr(lamps);
	return 0;
}

/* ================== Runtime reports ================== */

static void lamp_set_last_channels(struct la_lamp *lamp, u32 r, u32 g, u32 b, u32 intensity, bool changed)
{
	struct lamparray_device *ldev = lamp->ldev;

	lockdep_assert_held(&ldev->report_mutex);

	lamp->r = r;
	lamp->g = g;
	lamp->b = b;
	lamp->intensity = intensity;
	lamp->changed = changed;
}

static int lamparray_set_update_slot(struct lamp_update_slot *slot,
				     u32 r, u32 g, u32 b, u32 intensity)
{
	if (hid_set_field(slot->field, slot->r->usage_index, r) ||
	    hid_set_field(slot->field, slot->g->usage_index, g) ||
	    hid_set_field(slot->field, slot->b->usage_index, b) ||
	    hid_set_field(slot->field, slot->intensity->usage_index, intensity))
		return -EPROTO;

	return 0;
}

static int lamparray_set_multi_update_report_ranged(struct lamparray_device *ldev,
						    u32 idx_start, u32 idx_end,
						    u32 r, u32 g, u32 b, u32 intensity)
{
	struct lamp_multi_update_mapping *mapping = &ldev->multi_update_mapping;
	struct lamp_multi_update_id *lamp_id = &mapping->lamp_id;
	struct lamp_update_slot *slots = mapping->slots;
	u32 idx, idx_next = idx_start, s = 0;
	int ret = 0;

	lockdep_assert_held(&ldev->report_mutex);

	if (!mapping->report)
		return -ENOENT;

	if (WARN_ON(idx_end < idx_start || idx_end >= ldev->lamp_count))
		return -EINVAL;

	for (idx = idx_start; idx <= idx_end; idx++) {
		bool complete = idx == idx_end;

		if (hid_set_field(lamp_id->field, lamp_id->ids[s]->usage_index, idx)) {
			ret = -EPROTO;
			goto out;
		}

		ret = lamparray_set_update_slot(&slots[s++], r, g, b, intensity);
		if (ret)
			goto out;

		if (s < mapping->nr_slots && !complete)
			continue;

		/* Errors are non-fatal. */
		lamparray_set_field_entry(&mapping->lamp_update_flags,
					  complete ? LAMP_UPDATE_COMPLETE : 0);

		ret = lamparray_set_field_entry(&mapping->lamp_count, s);
		if (ret)
			goto out;

		hid_hw_request(ldev->hdev, mapping->report, HID_REQ_SET_REPORT);

		idx_next = idx + 1;
		s = 0;
	}

out:
	if (idx_next == idx_start) /* Nothing has been updated. */
		return ret;

	if (ldev->aggregation)
		ldev->aggregation->changed = true;

	for (idx = idx_start; idx < idx_next; idx++)
		lamp_set_last_channels(&ldev->lamps[idx], r, g, b, intensity, false);

	if (!ret) {
		la_dbg(ldev, "Multi Update: Lamp #%u-#%u (r=%u, g=%u, b=%u, i=%u)\n",
		       idx_start, idx_next - 1, r, g, b, intensity);
		return 0;
	}

	la_warn(ldev, "Incomplete Multi Update: Lamp #%u-#%u (r=%u, g=%u, b=%u, i=%u): %d\n",
		idx_start, idx_next - 1, r, g, b, intensity, ret);

	return ret;
}

static int lamparray_set_range_update_report(struct lamparray_device *ldev, u32 idx_start,
					     u32 idx_end, u32 r, u32 g, u32 b, u32 intensity)
{
	struct lamp_range_update_mapping *mapping = &ldev->range_update_mapping;
	struct lamp_range_update_id *lamp_id = &mapping->lamp_id;
	struct lamp_update_slot *slot = &mapping->slot;
	u32 idx;
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	if (!mapping->report)
		return -ENOENT;

	if (WARN_ON(idx_end < idx_start || idx_end >= ldev->lamp_count))
		return -EINVAL;

	if (hid_set_field(lamp_id->field, lamp_id->start->usage_index, idx_start) ||
	    hid_set_field(lamp_id->field, lamp_id->end->usage_index, idx_end))
		return -EPROTO;

	ret = lamparray_set_update_slot(slot, r, g, b, intensity);
	if (ret)
		return ret;

	/* Errors are non-fatal. */
	lamparray_set_field_entry(&mapping->lamp_update_flags, LAMP_UPDATE_COMPLETE);

	hid_hw_request(ldev->hdev, mapping->report, HID_REQ_SET_REPORT);

	for (idx = idx_start; idx <= idx_end; idx++)
		lamp_set_last_channels(&ldev->lamps[idx], r, g, b, intensity, false);

	if (ldev->aggregation)
		ldev->aggregation->changed = true;

	la_dbg(ldev, "Range Update: Lamp #%u-#%u (r=%u, g=%u, b=%u, i=%u)\n",
	       idx_start, idx_end, r, g, b, intensity);
	return 0;
}

static int lamparray_set_array_control_report(struct lamparray_device *ldev, bool autonomous)
{
	struct lamparray_control_mapping *mapping = &ldev->control_mapping;
	struct hid_device *hdev = ldev->hdev;
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	if (!mapping->report)
		return -ENOENT;

	ret = lamparray_set_field_entry(&mapping->autonomous_mode, autonomous);
	if (ret)
		return ret;

	hid_hw_request(hdev, mapping->report, HID_REQ_SET_REPORT);

	la_dbg(ldev, "Array Control: autonomous=%u\n", autonomous);
	return 0;
}

static int lamparray_update_range(struct lamparray_device *ldev, u32 idx_start, u32 idx_end,
				  u32 r, u32 g, u32 b, u32 intensity)
{
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	ret = lamparray_set_range_update_report(ldev, idx_start, idx_end, r, g, b, intensity);
	if (!ret)
		return 0;

	if (ret != -ENOENT)
		la_dbg(ldev, "Range Update failed, falling back to Multi Update: %d", ret);

	return lamparray_set_multi_update_report_ranged(ldev, idx_start, idx_end,
							r, g, b, intensity);
}

static int lamp_update(struct la_lamp *lamp, u32 r, u32 g, u32 b, u32 intensity)
{
	struct lamparray_device *ldev = lamp->ldev;
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	if (lamp->aggregated) {
		ret = lamparray_update_range(lamp->ldev, 0, ldev->lamp_count - 1,
					     r, g, b, intensity);
		if (!ret)
			lamp_set_last_channels(lamp, r, g, b, intensity, false);
	} else {
		ret = lamparray_update_range(lamp->ldev, lamp->idx, lamp->idx, r, g, b, intensity);
	}

	return ret;
}

/* ================== LED class device ================== */

static int lamparray_check_state(enum lamparray_state state)
{
	switch (state) {
	case LA_STATE_SOFTWARE:
		return 0;
	case LA_STATE_SHUTDOWN:
		return -ENODEV;
	case LA_STATE_HOLD:
	case LA_STATE_AUTONOMOUS:
		return -EBUSY;
	default:
		return -EINVAL;
	}
}

static int lamparray_request_state(struct lamparray_device *ldev, enum lamparray_state request)
{
	lockdep_assert_held(&ldev->report_mutex);

	if (ldev->state == request)
		return 0;

	switch (ldev->state) {
	case LA_STATE_SOFTWARE:
	case LA_STATE_AUTONOMOUS:
		switch (request) {
		case LA_STATE_HOLD:
		case LA_STATE_AUTONOMOUS:
			ldev->state = request;
			return 0;
		default:
			break;
		}
		fallthrough;
	default:
		switch (request) {
		case LA_STATE_SHUTDOWN:
			ldev->state = request;
			return 0;
		default:
			break;
		}
		return lamparray_check_state(ldev->state);
	}
}

static int lamparray_discard_state(struct lamparray_device *ldev, enum lamparray_state discard)
{
	lockdep_assert_held(&ldev->report_mutex);

	switch (ldev->state) {
	case LA_STATE_AUTONOMOUS:
	case LA_STATE_HOLD:
		if (ldev->state == discard) {
			ldev->state = LA_STATE_SOFTWARE;
			return 0;
		}
		fallthrough;
	default:
		return lamparray_check_state(ldev->state);
	}
}

static struct led_hw_trigger_type lamparray_autonomous_trigger_type;

static int lamparray_autonomous_trigger_activate(struct led_classdev *led_cdev)
{
	struct la_lamp *lamp = container_of(led_cdev, struct la_lamp, mc_cdev.led_cdev);
	struct lamparray_device *ldev = lamp->ldev;
	int ret;

	guard(mutex)(&ldev->report_mutex);

	ret = lamparray_request_state(ldev, LA_STATE_AUTONOMOUS);
	if (ret == -EBUSY && ldev->autonomous) /* hw control changed event */
		return 0;
	if (ret)
		return ret;

	/*
	 * No need to skip even when state == AUTONOMOUS, as the report is
	 * idempotent. This also synchronizes the hardware state with the
	 * software state if it's previously out of sync somehow.
	 */
	ret = lamparray_set_array_control_report(ldev, true);
	if (ret)
		lamparray_discard_state(ldev, LA_STATE_AUTONOMOUS);

	return ret;
}

static void lamparray_autonomous_trigger_deactivate(struct led_classdev *led_cdev)
{
	struct la_lamp *lamp = container_of(led_cdev, struct la_lamp, mc_cdev.led_cdev);
	struct lamparray_device *ldev = lamp->ldev;
	int ret;

	guard(mutex)(&ldev->report_mutex);

	/* Don't poke the hardware if the current state disallows. */ 
	ret = lamparray_discard_state(ldev, LA_STATE_AUTONOMOUS);
	if (ret)
		return;

	/* For the same reason, do not skip when state == SOFTWARE. */
	ret = lamparray_set_array_control_report(ldev, false);
	if (ret)
		la_warn(ldev, "Failed to deactivate autonomous mode: %d\n", ret);
}

static bool lamparray_autonomous_trigger_hw_offloaded(struct led_classdev *led_cdev)
{
	return true;
}

/* Protects trigger registration/unregistration. */
static DEFINE_MUTEX(lamparray_autonomous_trigger_mutex);
static struct kref lamparray_autonomous_trigger_kref;

static struct led_trigger lamparray_autonomous_trigger = {
	.name = "lamparray-autonomous",
	.activate = lamparray_autonomous_trigger_activate,
	.deactivate = lamparray_autonomous_trigger_deactivate,
	.hw_offloaded = lamparray_autonomous_trigger_hw_offloaded,
	.trigger_type = &lamparray_autonomous_trigger_type,
};

static int lamparray_autonomous_trigger_get(struct lamparray_device *ldev)
{
	int ret;

	if (kref_get_unless_zero(&lamparray_autonomous_trigger_kref))
		return 0;

	scoped_guard(mutex, &lamparray_autonomous_trigger_mutex) {
		if (kref_get_unless_zero(&lamparray_autonomous_trigger_kref))
			return 0;

		ret = led_trigger_register(&lamparray_autonomous_trigger);
		if (!ret)
			kref_init(&lamparray_autonomous_trigger_kref);
	}

	if (ret) {
		la_warn(ldev, "Failed to register LED trigger %s: %d\n",
			lamparray_autonomous_trigger.name, ret);
	} else {
		la_dbg(ldev, "Registered LED trigger %s\n", lamparray_autonomous_trigger.name);
	}
	return ret;
}

static void lamparray_autonomous_trigger_release(struct kref *kref)
{
	led_trigger_unregister(&lamparray_autonomous_trigger);
	mutex_unlock(&lamparray_autonomous_trigger_mutex);
}

static void lamparray_autonomous_trigger_put(struct lamparray_device *ldev)
{
	if (!kref_put_mutex(&lamparray_autonomous_trigger_kref,
			    lamparray_autonomous_trigger_release,
			    &lamparray_autonomous_trigger_mutex))
		return;

	la_dbg(ldev, "Unregistered LED trigger %s\n", lamparray_autonomous_trigger.name);
}

static void lamp_sync_aggr_multi_color(struct la_lamp *lamp)
{
	struct lamparray_device *ldev = lamp->ldev;
	u64 r = 0, g = 0, b = 0, intensity = 0;
	u32 idx;

	lockdep_assert_held(&ldev->report_mutex);

	for (idx = 0; idx < ldev->lamp_count; idx++) {
		r += ldev->lamps[idx].r;
		g += ldev->lamps[idx].g;
		b += ldev->lamps[idx].b;
		intensity += ldev->lamps[idx].intensity;
	}

	r = DIV_U64_ROUND_CLOSEST(r, ldev->lamp_count);
	g = DIV_U64_ROUND_CLOSEST(g, ldev->lamp_count);
	b = DIV_U64_ROUND_CLOSEST(b, ldev->lamp_count);
	intensity = DIV_U64_ROUND_CLOSEST(intensity, ldev->lamp_count);

	lamp_set_last_channels(lamp, r, g, b, intensity, false);

	la_dbg(ldev, "Aggregation sync: r=%u, g=%u, b=%u, i=%u\n",
	       lamp->r, lamp->g, lamp->b, lamp->intensity);
}

static void lamp_sync_aggr_fixed_color(struct la_lamp *lamp)
{
	struct lamparray_device *ldev = lamp->ldev;
	u64 intensity = 0;
	u32 idx;

	lockdep_assert_held(&ldev->report_mutex);

	for (idx = 0; idx < ldev->lamp_count; idx++)
		intensity += ldev->lamps[idx].intensity;

	lamp->intensity = DIV_U64_ROUND_CLOSEST(intensity, ldev->lamp_count);
}

static u32 lamp_recalculate_multi_color(struct la_lamp *lamp)
{
	struct led_classdev_mc *mc_cdev = &lamp->mc_cdev;
	struct led_classdev *led_cdev = &mc_cdev->led_cdev;
	struct lamparray_device *ldev = lamp->ldev;
	int i;

	lockdep_assert_held(&ldev->report_mutex);

	if (!lamp->changed)
		return lamp->intensity;

	if (lamp->aggregated)
		lamp_sync_aggr_multi_color(lamp);

	if (lamp->intensity_level_count > 1)
		led_cdev->brightness = lamp->intensity;
	else
		led_cdev->brightness = lamp->intensity == 0 ? LED_OFF : led_cdev->max_brightness;

	for (i = 0; i < mc_cdev->num_colors; i++) {
		struct mc_subled *subled = &mc_cdev->subled_info[i];

		switch (subled->color_index) {
		case LED_COLOR_ID_RED:
			subled->intensity = lamp->r;
			break;
		case LED_COLOR_ID_GREEN:
			subled->intensity = lamp->g;
			break;
		case LED_COLOR_ID_BLUE:
			subled->intensity = lamp->b;
			break;
		}
	}

	lamp->changed = false;

	return lamp->intensity;
}

static u32 lamp_recalculate_fixed_color(struct la_lamp *lamp)
{
	struct lamparray_device *ldev = lamp->ldev;

	lockdep_assert_held(&ldev->report_mutex);

	if (!lamp->changed)
		return lamp->intensity;

	if (lamp->aggregated)
		lamp_sync_aggr_fixed_color(lamp);

	lamp->changed = false;

	return lamp->intensity;
}

static int lamparray_multi_color_brightness_set(struct led_classdev *led_cdev,
						enum led_brightness brightness)
{
	struct led_classdev_mc *mc_cdev = lcdev_to_mccdev(led_cdev);
	struct la_lamp *lamp = container_of(mc_cdev, struct la_lamp, mc_cdev);
	struct lamparray_device *ldev = lamp->ldev;
	u32 r = 0, g = 0, b = 0, intensity;
	int ret, i;

	guard(mutex)(&ldev->report_mutex);
	
	ret = lamparray_request_state(ldev, LA_STATE_SOFTWARE);
	if (ret)
		return ret;

	if (lamp->intensity_level_count > 1) {
		/* Passthrough RGB and Intensity channels. */
		intensity = brightness;
		brightness = brightness == LED_OFF ? 0 : led_cdev->max_brightness;
	} else {
		/* Simulate brightness via RGB channels. */
		intensity = lamp->intensity_level_count;
	}

	ret = led_mc_calc_color_components(mc_cdev, brightness);
	if (ret)
		return ret;
		
	/* This does nothing on fixed-color LEDS due to num_colors == 0. */
	for (i = 0; i < mc_cdev->num_colors; i++) {
		struct mc_subled *subled = &mc_cdev->subled_info[i];

		switch (subled->color_index) {
		case LED_COLOR_ID_RED:
			r = subled->brightness;
			break;
		case LED_COLOR_ID_GREEN:
			g = subled->brightness;
			break;
		case LED_COLOR_ID_BLUE:
			b = subled->brightness;
			break;
		}
	}

	return lamp_update(lamp, r, g, b, intensity);
}

static enum led_brightness lamparray_multi_color_brightness_get(struct led_classdev *led_cdev)
{
	struct la_lamp *lamp = container_of(led_cdev, struct la_lamp, mc_cdev.led_cdev);
	struct lamparray_device *ldev = lamp->ldev;

	guard(mutex)(&ldev->report_mutex);

	return lamp_recalculate_multi_color(lamp);
}

static int lamparray_fixed_color_brightness_set(struct led_classdev *led_cdev,
						enum led_brightness brightness)
{
	struct la_lamp *lamp = container_of(led_cdev, struct la_lamp, mc_cdev.led_cdev);
	struct lamparray_device *ldev = lamp->ldev;
	u32 r, g, b;
	int ret;

	guard(mutex)(&ldev->report_mutex);

	ret = lamparray_request_state(ldev, LA_STATE_SOFTWARE);
	if (ret)
		return ret;

	r = brightness == LED_OFF ? 0 : lamp->red_level_count;
	g = brightness == LED_OFF ? 0 : lamp->green_level_count;
	b = brightness == LED_OFF ? 0 : lamp->blue_level_count;

	return lamp_update(lamp, r, g, b, brightness);
}

static enum led_brightness lamparray_fixed_color_brightness_get(struct led_classdev *led_cdev)
{
	struct la_lamp *lamp = container_of(led_cdev, struct la_lamp, mc_cdev.led_cdev);
	struct lamparray_device *ldev = lamp->ldev;

	guard(mutex)(&ldev->report_mutex);

	return lamp_recalculate_fixed_color(lamp);
}

static int lamp_compose_name(struct la_lamp *lamp, const char *color)
{
	struct lamparray_device *ldev = lamp->ldev;
	const char *kind = NULL;
	char buf[20];

	if (ldev->lamp_array_kind < LAMP_ARRAY_KIND_MAX)
		kind = lamp_array_kind_name[ldev->lamp_array_kind];

	if (!kind) {
		snprintf(buf, sizeof(buf), "unknown%u", ldev->lamp_array_kind);
		kind = buf;
	}

	if (lamp->aggregated) {
		snprintf(lamp->name, sizeof(lamp->name), "lamparray%d-%s:%s:array",
			 ldev->ida, kind, color);
	} else {
		snprintf(lamp->name, sizeof(lamp->name), "lamparray%d-%s:%s:lamp%d",
			 ldev->ida, kind, color, lamp->idx);
	}

	lamp->mc_cdev.led_cdev.name = lamp->name;
	return 0;
}

static int lamp_init_multi_color(struct la_lamp *lamp)
{
	struct led_classdev_mc *mc_cdev = &lamp->mc_cdev;
	struct led_classdev *led_cdev = &mc_cdev->led_cdev;

	int i = 0;

	if (lamp->red_level_count) {
		lamp->subleds[i].color_index	= LED_COLOR_ID_RED;
		lamp->subleds[i].max_intensity	= lamp->red_level_count;
		lamp->subleds[i++].intensity	= lamp->red_level_count;
	}

	if (lamp->green_level_count) {
		lamp->subleds[i].color_index	= LED_COLOR_ID_GREEN;
		lamp->subleds[i].max_intensity	= lamp->green_level_count;
		lamp->subleds[i++].intensity	= lamp->green_level_count;
	}

	if (lamp->blue_level_count) {
		lamp->subleds[i].color_index	= LED_COLOR_ID_BLUE;
		lamp->subleds[i].max_intensity	= lamp->blue_level_count;
		lamp->subleds[i++].intensity	= lamp->blue_level_count;
	}

	mc_cdev->subled_info = lamp->subleds;
	mc_cdev->num_colors = i;

	led_cdev->brightness_get = lamparray_multi_color_brightness_get;
	led_cdev->brightness_set_blocking = lamparray_multi_color_brightness_set;
	if (lamp->intensity_level_count > 1) {
		/* Passthrough Intensity as brightness. */
		led_cdev->max_brightness = lamp->intensity_level_count;
	} else {
		/* Simulate brightness via RGB channels. */
		led_cdev->max_brightness = max3(lamp->red_level_count,
						lamp->green_level_count,
						lamp->blue_level_count);
	}

	return lamp_compose_name(lamp, i == 3 ? "rgb" : "multi");
}

static int lamp_init_fixed_color(struct la_lamp *lamp)
{
	struct led_classdev *led_cdev = &lamp->mc_cdev.led_cdev;
	struct lamparray_device *ldev = lamp->ldev;

	static const struct {
		const char *color;
		u8 r, g, b;
	} colors[] = {
		{"white",  255, 255, 255},
		{"red",    255,   0,   0},
		{"green",    0, 255,   0},
		{"blue",     0,   0, 255},
		{"amber",  255, 191,   0},
		{"violet", 127,   0, 255},
		{"yellow", 255, 255,   0},
		{"purple", 255,   0, 255},
		{"orange", 255, 127,   0},
		{"pink",   255, 170, 255},
		{"cyan",     0, 255, 255},
		{"lime",   170, 255,   0}
	};
	const char *best_color = NULL;
	u32 min_dist = U32_MAX;
	u32 max_ch, r, g, b, i;

	if (!lamp->intensity_level_count) {
		la_err(ldev, "Nothing to tune\n");
		return -ENODEV;
	}

	r = lamp->red_level_count;
	g = lamp->green_level_count;
	b = lamp->blue_level_count;
	max_ch = max3(r, g, b);

	led_cdev->brightness_get = lamparray_fixed_color_brightness_get;
	led_cdev->brightness_set_blocking = lamparray_fixed_color_brightness_set;
	led_cdev->max_brightness = lamp->intensity_level_count;

	if (!max_ch)
		return lamp_compose_name(lamp, ""); /* unknown color */

	/* Normalize to 0-255. */
	r = DIV_ROUND_CLOSEST_ULL(mul_u32_u32(r, 255), max_ch);
	g = DIV_ROUND_CLOSEST_ULL(mul_u32_u32(g, 255), max_ch);
	b = DIV_ROUND_CLOSEST_ULL(mul_u32_u32(b, 255), max_ch);

	for (i = 0; i < ARRAY_SIZE(colors); i++) {
		u8 dr = abs(r - colors[i].r);
		u8 dg = abs(g - colors[i].g);
		u8 db = abs(b - colors[i].b);
		u32 dist = dr * dr + dg * dg + db * db;

		if (!best_color || dist < min_dist) {
			best_color = colors[i].color;
			min_dist = dist;
		}
	}

	return lamp_compose_name(lamp, best_color);
}

static int lamp_init(struct la_lamp *lamp)
{
	struct led_classdev *led_cdev = &lamp->mc_cdev.led_cdev;
	struct lamparray_device *ldev = lamp->ldev;

	if (lamp->is_programmable &&
	    (!!lamp->red_level_count + !!lamp->green_level_count + !!lamp->blue_level_count < 2)) {
		la_warn(ldev, "Bogus programmable Lamp #%u\n", lamp->idx);
		lamp->is_programmable = 0;
	}

	led_cdev->flags = LED_HW_PLUGGABLE;
#ifdef CONFIG_HIDRAW_SNOOP
	led_cdev->flags |= LED_BRIGHT_HW_CHANGED;
#endif

	return lamp->is_programmable ? lamp_init_multi_color(lamp) : lamp_init_fixed_color(lamp);
}

/* Provide the trigger only if we can tune the whole Lamp Array. */
static struct la_lamp *lamparray_get_autonomous_lamp(struct lamparray_device *ldev)
{
	if (ldev->aggregation)
		return ldev->aggregation;

	if (ldev->lamp_count == 1)
		return &ldev->lamps[0];

	return NULL;
}

static void lamparray_init_autonomous_trigger(struct lamparray_device *ldev)
{
	struct lamparray_control_mapping *mapping = &ldev->control_mapping;
	struct led_classdev *led_cdev;
	struct la_lamp *lamp;
	int ret = -ENOENT;

	if (!mapping->report)
		return;

	ret = lamparray_set_field_entry(&mapping->autonomous_mode, 1);
	if (ret) {
		la_warn(ldev, "Lamp Array Control Report is bogus: %d\n", ret);
		return;
	}

	lamp = lamparray_get_autonomous_lamp(ldev);
	if (!lamp)
		goto deactivate;

	led_cdev = &lamp->mc_cdev.led_cdev;

	if (lamparray_autonomous_trigger_get(ldev))
		goto deactivate;

	/* Devices with autonomous mode have enabled it by default. */
	led_cdev->default_trigger = lamparray_autonomous_trigger.name;
	led_cdev->hw_control_trigger = lamparray_autonomous_trigger.name;
	led_cdev->trigger_type = &lamparray_autonomous_trigger_type;
#ifdef CONFIG_HIDRAW_SNOOP
	led_cdev->flags |= LED_TRIG_HW_CHANGED;
#endif

	return;

deactivate:
	/*
	 * Autonomous mode applies to the whole Lamp Array and prevents further
	 * tuning.
	 *
	 * Disable autonomous mode if we can't provide the trigger.
	 */
	scoped_guard(mutex, &ldev->report_mutex)
		lamparray_set_array_control_report(ldev, false);
}

static int lamp_register_led(struct la_lamp *lamp)
{
	struct lamparray_device *ldev = lamp->ldev;
	struct device *dev = &ldev->hdev->dev;
	const char *aggregation_type;
	const char *led_type;
	int ret;

	if (lamp->is_programmable) {
		ret = led_classdev_multicolor_register(dev, &lamp->mc_cdev);
		led_type = "MC";
	} else {
		ret = led_classdev_register(dev, &lamp->mc_cdev.led_cdev);
		led_type = "";
	}

	aggregation_type = lamp->aggregated ? "Aggregation " : "";

	if (ret)
		la_err(ldev, "Failed to register %s%sLED classdev #%u: %d\n",
		       aggregation_type, led_type, lamp->idx, ret);
	else
		la_dbg(ldev, "%s%sLED classdev #%u registered\n",
		       aggregation_type, led_type, lamp->idx);

	return ret;
}

static void lamp_unregister_led(struct la_lamp *lamp)
{
	if (lamp->is_programmable)
		led_classdev_multicolor_unregister(&lamp->mc_cdev);
	else
		led_classdev_unregister(&lamp->mc_cdev.led_cdev);
}

static void lamparray_reset(struct lamparray_device *ldev)
{
	struct la_lamp *lamp = lamparray_get_autonomous_lamp(ldev);
	
	if (lamp && lamp->mc_cdev.led_cdev.trigger_type)
		lamparray_autonomous_trigger_put(ldev);

	/*
	 * The default state when powering up the device is either with
	 * autonomous mode enabled (if supported) or with all lamps turned off.
	 *
	 * Reset the device to the said state.
	 */
	scoped_guard(mutex, &ldev->report_mutex) {
		/*
		 * No need to reset any lamp on success, as autonomous mode
		 * overrides per-lamp settings.
		 */
		if (!lamparray_set_array_control_report(ldev, true))
			break;

		lamparray_update_range(ldev, 0, ldev->lamp_count - 1, 0, 0, 0, 0);
	}

	kfree(ldev->aggregation);
	kvfree(ldev->lamps);

	hid_hw_wait(ldev->hdev);
}

static int lamparray_register_leds(struct lamparray_device *ldev)
{
	u32 idx;
	int ret;

	if (ldev->aggregation) {
		ret = lamp_init(ldev->aggregation);
		if (ret)
			return ret;
	}

	for (idx = 0; idx < ldev->lamp_count; idx++) {
		ret = lamp_init(&ldev->lamps[idx]);
		if (ret)
			return ret;
	}

	lamparray_init_autonomous_trigger(ldev);

	if (ldev->aggregation) {
		ret = lamp_register_led(ldev->aggregation);
		if (ret)
			goto err;
	}

	for (idx = 0; idx < ldev->lamp_count; idx++) {
		ret = lamp_register_led(&ldev->lamps[idx]);
		if (ret)
			goto err_lamps;
	}

	return 0;

err_lamps:
	scoped_guard(mutex, &ldev->report_mutex)
		lamparray_request_state(ldev, LA_STATE_SHUTDOWN);

	while (idx--)
		lamp_unregister_led(&ldev->lamps[idx]);

	if (ldev->aggregation)
		lamp_unregister_led(ldev->aggregation);

err:
	lamparray_reset(ldev);

	return ret;
}

static void lamparray_unregister_leds(struct lamparray_device *ldev)
{
	u32 idx = ldev->lamp_count;

	/*
	 * Gate requests from the LED core, as resetting the device ourselves is
	 * much faster than the LED core's per-lamp requests.
	 */
	scoped_guard(mutex, &ldev->report_mutex)
		lamparray_request_state(ldev, LA_STATE_SHUTDOWN);

	while (idx--)
		lamp_unregister_led(&ldev->lamps[idx]);

	if (ldev->aggregation)
		lamp_unregister_led(ldev->aggregation);

	lamparray_reset(ldev);
}

/* ================== Holder tracking ================== */

#ifdef CONFIG_HIDRAW_SNOOP

static int lamparray_extract_update_slot(struct lamparray_device *ldev,
					 struct lamp_update_slot *slot, const u8 *buf,
					 u32 *r, u32 *g, u32 *b, u32 *intensity)
{
	return lamparray_extract_usage(ldev, slot->field, slot->r, buf, r) ?:
	       lamparray_extract_usage(ldev, slot->field, slot->g, buf, g) ?:
	       lamparray_extract_usage(ldev, slot->field, slot->b, buf, b) ?:
	       lamparray_extract_usage(ldev, slot->field, slot->intensity, buf, intensity);
}

static void lamparray_extract_multi_update_report(struct lamparray_device *ldev,
						  const u8 *buf, size_t size)
{
	struct lamp_multi_update_mapping *mapping = &ldev->multi_update_mapping;
	struct lamp_multi_update_id *lamp_id = &mapping->lamp_id;
	struct lamp_update_slot *slots = mapping->slots;
	bool changed = false;
	u32 count, s;
	int ret = 0;

	lockdep_assert_held(&ldev->report_mutex);

	if (size < DIV_ROUND_UP(mapping->report->size, 8)) {
		ret = -EINVAL;
		goto err;
	}

	ret = lamparray_extract_field_entry(ldev, &mapping->lamp_count, buf, &count);
	if (ret)
		goto err;

	count = min(count, mapping->nr_slots);

	for (s = 0; s < count; s++) {
		u32 idx, r, g, b, intensity;

		ret = lamparray_extract_usage(ldev, lamp_id->field, lamp_id->ids[s], buf, &idx);
		if (ret)
			goto err;

		ret = lamparray_extract_update_slot(ldev, &slots[s], buf, &r, &g, &b, &intensity);
		if (ret)
			goto err;

		if (idx >= ldev->lamp_count)
			continue;

		la_dbg(ldev, "Multi Update (hidraw): Lamp #%u (r=%u, g=%u, b=%u, i=%u)\n",
		       idx, r, g, b, intensity);

		lamp_set_last_channels(&ldev->lamps[idx], r, g, b, intensity, true);
		changed = true;
	}

	if (changed && ldev->aggregation)
		ldev->aggregation->changed = true;

	return;

err:
	la_dbg(ldev, "Failed to extract Multi Update: %d\n", ret);
}

static void lamparray_extract_range_update_report(struct lamparray_device *ldev,
						  const u8 *buf, size_t size)
{
	struct lamp_range_update_mapping *mapping = &ldev->range_update_mapping;
	struct lamp_update_slot *slot = &mapping->slot;
	struct lamp_range_update_id *lamp_id = &mapping->lamp_id;
	u32 idx_start, idx_end, idx, r, g, b, intensity;
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	if (size < DIV_ROUND_UP(mapping->report->size, 8)) {
		ret = -EINVAL;
		goto err;
	}

	ret = lamparray_extract_usage(ldev, lamp_id->field, lamp_id->start, buf, &idx_start) ?:
	      lamparray_extract_usage(ldev, lamp_id->field, lamp_id->end, buf, &idx_end);
	if (ret)
		goto err;

	if (idx_start > idx_end || idx_start >= ldev->lamp_count) {
		ret = -EPROTO;
		goto err;
	}

	idx_end = min(idx_end, ldev->lamp_count - 1);

	lamparray_extract_update_slot(ldev, slot, buf, &r, &g, &b, &intensity);

	la_dbg(ldev, "Range Update (hidraw): Lamp #%u-#%u (r=%u, g=%u, b=%u, i=%u)\n",
	       idx_start, idx_end, r, g, b, intensity);

	for (idx = idx_start; idx <= idx_end; idx++)
		lamp_set_last_channels(&ldev->lamps[idx], r, g, b, intensity, true);

	if (ldev->aggregation)
		ldev->aggregation->changed = true;

	return;

err:
	la_dbg(ldev, "Failed to extract Range Update: %d\n", ret);
}

static void lamparray_extract_array_control_report(struct lamparray_device *ldev,
						   const u8 *buf, size_t size)
{
	struct lamparray_control_mapping *mapping = &ldev->control_mapping;
	u32 autonomous;
	int ret;

	lockdep_assert_held(&ldev->report_mutex);

	if (size < DIV_ROUND_UP(mapping->report->size, 8)) {
		ret = -EINVAL;
		goto err;
	}

	ret = lamparray_extract_field_entry(ldev, &mapping->autonomous_mode, buf, &autonomous);
	if (ret)
		goto err;

	la_dbg(ldev, "Array Control (hidraw): autonomous=%u\n", autonomous);

	if (ldev->autonomous != !!autonomous) {
		struct la_lamp *lamp = lamparray_get_autonomous_lamp(ldev);

		if (lamp && lamp->mc_cdev.led_cdev.trigger_type) {
			ldev->autonomous = autonomous;
			led_trigger_notify_hw_control_changed(&lamp->mc_cdev.led_cdev, autonomous);
		}
	}

	return;

err:
	la_dbg(ldev, "Failed to extract Range Update: %d\n", ret);
}

struct lamparray_holder {
	struct list_head node;
	unsigned long id;
};

static bool lamparray_add_holder(struct lamparray_device *ldev, unsigned long id)
{
	struct lamparray_holder *holder;
	bool held;

	lockdep_assert_held(&ldev->holder_mutex);

	la_dbg(ldev, "Hold\n");

	held = !list_empty(&ldev->holders);

	holder = kzalloc_obj(*holder);
	if (!holder) {
		la_warn(ldev, "Failed to track holder: %d\n", -ENOMEM);
		return false;
	}

	holder->id = id;
	list_add(&holder->node, &ldev->holders);

	return !held;
}

static bool lamparray_del_holder(struct lamparray_device *ldev, struct lamparray_holder *holder)
{
	lockdep_assert_held(&ldev->holder_mutex);

	la_dbg(ldev, "Unhold\n");

	list_del(&holder->node);
	kfree(holder);

	return list_empty(&ldev->holders);
}

static struct lamparray_device *lamparray_find_device_by_report(struct hid_lamparray *la, int id)
{
	struct lamparray_device *ldev;

	list_for_each_entry(ldev, &la->devices, node) {
		struct hid_report *reports[] = {
			ldev->attributes_mapping.report,
			ldev->attributes_request_mapping.report,
			ldev->attributes_response_mapping.report,
			ldev->multi_update_mapping.report,
			ldev->range_update_mapping.report,
			ldev->control_mapping.report,
		};
		int i;

		for (i = 0; i < ARRAY_SIZE(reports); i++) {
			if (reports[i] && reports[i]->id == id)
				return ldev;
		}
	}

	return NULL;
}

static struct lamparray_holder *lamparray_find_holder(struct lamparray_device *ldev,
						      unsigned long source)
{
	struct lamparray_holder *holder;

	list_for_each_entry(holder, &ldev->holders, node) {
		if (holder->id == source)
			return holder;
	}

	return NULL;
}

static void lamparray_release_holder(struct lamparray_device *ldev, unsigned long source)
{
	struct lamparray_holder *holder;

	guard(mutex)(&ldev->holder_mutex);

	holder = lamparray_find_holder(ldev, source);
	if (holder && lamparray_del_holder(ldev, holder)) {
		guard(mutex)(&ldev->report_mutex);

		lamparray_discard_state(ldev, LA_STATE_HOLD);
	}
}

static void lamparray_handle_report(struct lamparray_device *ldev, const struct hidraw_event *event)
{
	struct lamparray_holder *holder;
	bool request = false;
	const u8 *buf;
	size_t size;
	int ret;

	guard(mutex)(&ldev->holder_mutex);

	holder = lamparray_find_holder(ldev, event->source);
	if (!holder)
		request = lamparray_add_holder(ldev, event->source);

	guard(mutex)(&ldev->report_mutex);

	if (request) {
		ret = lamparray_request_state(ldev, LA_STATE_HOLD);
		if (ret)
			return;
	}

	if (event->size < 1 || event->buf[0] != event->id)
		return;

	size = event->size - 1;
	buf = event->buf + 1;

	if (ldev->multi_update_mapping.report &&
	    event->id == ldev->multi_update_mapping.report->id)
		lamparray_extract_multi_update_report(ldev, buf, size);
	else if (ldev->range_update_mapping.report &&
		 event->id == ldev->range_update_mapping.report->id)
		lamparray_extract_range_update_report(ldev, buf, size);
	else if (ldev->control_mapping.report &&
		 event->id == ldev->control_mapping.report->id)
		lamparray_extract_array_control_report(ldev, buf, size);
}

static void lamparray_hidraw_snoop(struct hid_device *hdev,
				   const struct hidraw_event *event, void *data)
{
	struct hid_lamparray *la = data;
	struct lamparray_device *ldev;

	if (event->id == HIDRAW_EVENT_RELEASE || event->id == HIDRAW_EVENT_REVOKE) {
		list_for_each_entry(ldev, &la->devices, node) {
			lamparray_release_holder(ldev, event->source);
		}
		return;
	}

	if (event->report_type != HID_FEATURE_REPORT)
		return;

	ldev = lamparray_find_device_by_report(la, event->id);
	if (ldev)
		lamparray_handle_report(ldev, event);
}

static int lamparray_start_holder_tracking(struct hid_lamparray *la)
{
	struct lamparray_device *ldev;

	list_for_each_entry(ldev, &la->devices, node) {
		struct hid_report *reports[] = {
			ldev->attributes_mapping.report,
			ldev->attributes_request_mapping.report,
			ldev->attributes_response_mapping.report,
			ldev->multi_update_mapping.report,
			ldev->range_update_mapping.report,
			ldev->control_mapping.report,
		};
		int i;

		mutex_init(&ldev->holder_mutex);
		INIT_LIST_HEAD(&ldev->holders);

		for (i = 0; i < ARRAY_SIZE(reports); i++) {
			if (reports[i])
				__set_bit(reports[i]->id, la->hidraw_snoop_ops.event_mask);
		}
	}

	__set_bit(HIDRAW_EVENT_RELEASE, la->hidraw_snoop_ops.event_mask);
	__set_bit(HIDRAW_EVENT_REVOKE, la->hidraw_snoop_ops.event_mask);

	la->hidraw_snoop_ops.snoop = lamparray_hidraw_snoop;
	la->hidraw_snoop_ops.data = la;

	return hidraw_snoop_register(la->hdev, &la->hidraw_snoop_ops);
}

static void lamparray_stop_holder_tracking(struct hid_lamparray *la)
{
	struct lamparray_device *ldev;
	struct lamparray_holder *p, *n;

	hidraw_snoop_unregister(la->hdev, &la->hidraw_snoop_ops);

	/* No need to re-enable sysfs as we are unregistering LEDs. */
	list_for_each_entry(ldev, &la->devices, node) {
		list_for_each_entry_safe(p, n, &ldev->holders, node) {
			list_del(&p->node);
			kfree(p);
		}
	}
}

#else /* !CONFIG_HIDRAW_SNOOP */

static inline int lamparray_start_holder_tracking(struct hid_lamparray *la)
{
	return 0;
}

static inline void lamparray_stop_holder_tracking(struct hid_lamparray *la) { }

#endif /* CONFIG_HIDRAW_SNOOP */

static const struct hid_device_id lamparray_quirk_table[] = {
	{ HID_USB_DEVICE(USB_VENDOR_ID_QHE, 0xfe0c),
		.driver_data = (kernel_ulong_t)&(const struct lamparray_quirk) {
			.manufacturer = "WeAct Studio",
			.product = "Keyboard 3 Mini",
			.flags = LA_QUIRK_FLAG_RANGE_UPDATE,
		}},
	{}
};

static void lamparray_match_quirk_table(struct hid_lamparray *la)
{
	const struct hid_device_id *id = lamparray_quirk_table;
	const struct lamparray_quirk *quirk = NULL;
	struct hid_device *hdev = la->hdev;
	struct usb_device *udev;

	while (1) {
		id = hid_match_id(hdev, id);
		if (!id)
			return;

		quirk = (const struct lamparray_quirk *)id->driver_data;

		if (hdev->bus != BUS_USB)
			break;

		udev = hid_to_usb_dev(hdev);

		/*
		 * !quirk->usb_manufacturer		=> match any manufacturer string
		 * quirk->usb_manufacturer == ""	=> match no or empty manufacturer string
		 * (otherwise)				=> exact match
		 *
		 * Ditto for quirk->usb_product.
		 */
		if ((!quirk->manufacturer ||
		     !strcmp(quirk->manufacturer, udev->manufacturer ?: "")) &&
		    (!quirk->product ||
		     !strcmp(quirk->product, udev->product ?: "")))
			break;

		id++;
	}

	if (!quirk)
		return;

	memcpy(&la->quirk, quirk, sizeof(la->quirk));
}

static void lamparray_match_quirk_param(struct hid_lamparray *la, char *str)
{
	unsigned long mask_flags, unmask_flags;
	struct hid_device_id tmp_table[2] = {};
	struct hid_device *hdev = la->hdev;
	char *p, *id;

	if (!str || !*str)
		return; /* Empty entry */

	tmp_table[0].group = HID_GROUP_ANY;

	/* Format: BUS:VID:PID:flag1|!flag2|flag3=789|... */
	p = str;
	id = strsep(&p, ":");
	if (!id)
		goto missing_field;

	if (!strcmp(id, "*"))
		tmp_table[0].bus = HID_BUS_ANY;
	else if (kstrtou16(id, 16, &tmp_table[0].bus))
		goto invalid_hex;

	id = strsep(&p, ":");
	if (!id)
		goto missing_field;

	if (!strcmp(id, "*"))
		tmp_table[0].vendor = HID_ANY_ID;
	else if (kstrtou32(id, 16, &tmp_table[0].vendor))
		goto invalid_hex;

	id = strsep(&p, ":");
	if (!id)
		goto missing_field;

	if (!strcmp(id, "*"))
		tmp_table[0].product = HID_ANY_ID;
	else if (kstrtou32(id, 16, &tmp_table[0].product))
		goto invalid_hex;

	if (!hid_match_id(hdev, tmp_table))
		return;

	hid_dbg(la->hdev, "Matched lamparray_quirks entry: %s", str);

	mask_flags = 0;
	unmask_flags = 0;
	while (p && *p) {
		char *key_str = strsep(&p, "|");
		char *val_str = NULL;
		unsigned long bit_mask;
		bool unmask;
		u32 val;
		int i;

		if (*key_str == '!') {
			unmask = true;
			key_str++;
		} else {
			unmask = false;
			val_str = key_str;
			key_str = strsep(&val_str, "=");
		}

		bit_mask = quirk_name_to_flag(key_str);
		if (!bit_mask)
			goto unknown_flag;

		if (unmask) {
			unmask_flags |= bit_mask;
			continue;
		}

		for_each_array_attribute_in_quirk(i, bit_mask) {
			if (!val_str)
				goto missing_val;
			if (kstrtou32(val_str, 0, &val))
				goto invalid_val;
			la->quirk.array_attributes[i] = val;
			val_str = NULL;
			break;
		}

		for_each_lamp_attribute_in_quirk(i, bit_mask) {
			if (!val_str)
				goto missing_val;
			if (kstrtou32(val_str, 0, &val))
				goto invalid_val;
			la->quirk.lamp_attributes[i] = val;
			val_str = NULL;
			break;
		}

		if (val_str)
			goto extra_val;

		mask_flags |= bit_mask;
		continue;

unknown_flag:
		hid_warn(la->hdev, "Unknown flag %s in lamparray_quirks: %s", key_str, str);
		continue;
invalid_val:
		hid_warn(la->hdev, "Flag %s got an invalid value %s in lamparray_quirks: %s\n",
			 key_str, val_str, str);
		continue;
missing_val:
		hid_warn(la->hdev, "Flag %s requires a value in lamparray_quirks: %s\n",
			 key_str, str);
		continue;
extra_val:
		hid_warn(la->hdev, "Flag %s got an extra value %s in lamparray_quirks: %s\n",
			 key_str, val_str, str);
	}

	la->quirk.flags &= ~unmask_flags;
	la->quirk.flags |= mask_flags;
	return;

missing_field:
	hid_warn(la->hdev, "A mandatory field is missing in lamparray_quirks: %s\n", str);
	return;
invalid_hex:
	hid_warn(la->hdev, "Invalid hex id %s in lamparray_quirks: %s\n", id, str);
}

static void lamparray_match_param_quirks(struct hid_lamparray *la)
{
	char *p, *entry;
	char *quirks __free(kfree) = kstrdup(lamparray_quirks ?: "", GFP_KERNEL);

	if (!quirks)
		return;

	p = quirks;
	while ((entry = strsep(&p, ";")))
		lamparray_match_quirk_param(la, entry);
}

static int lamparray_configure_device(struct lamparray_device *ldev)
{
	int ret;

	ret = ida_alloc(&la_ida, GFP_KERNEL);
	if (ret < 0)
		goto err;

	ldev->ida = ret;
	mutex_init(&ldev->report_mutex);

	ret = lamparray_check_reports(ldev);
	if (ret)
		goto err_ida;

	ret = lamparray_parse_array_attributes(ldev);
	if (ret)
		goto err_ida;

	ret = lamparray_parse_lamps_attributes(ldev);
	if (ret)
		goto err_ida;

	ret = lamparray_register_leds(ldev);
	if (ret)
		goto err_ida;

	ldev->initialized = true;

	return 0;

err_ida:
	mutex_destroy(&ldev->report_mutex);
	ida_free(&la_ida, ldev->ida);
err:
	hid_err(ldev->hdev, "Failed to register LampArray: %d\n", ret);
	return ret;
}

static void lamparray_destroy_device(struct lamparray_device *ldev)
{
	if (ldev->initialized) {
		lamparray_unregister_leds(ldev);
		mutex_destroy(&ldev->report_mutex);
		ida_free(&la_ida, ldev->ida);
	}

	list_del(&ldev->node);
	kfree(ldev);
}

static bool hid_lamparray_plugin_bound(struct hid_device *hdev, void *priv)
{
	struct hid_lamparray *la = priv;
	struct lamparray_device *ldev;

	list_for_each_entry(ldev, &la->devices, node) {
		if (ldev->initialized)
			return true;
	}

	return false;
}

static int __hid_lamparray_configured(struct hid_device *hdev, struct hid_lamparray *la)
{
	struct lamparray_device *ldev, *tmp;
	int ret = -ENODEV;

	if (hid_lamparray_plugin_bound(hdev, la))
		return 0;

	lamparray_match_quirk_table(la);
	lamparray_match_param_quirks(la);

	list_for_each_entry_safe(ldev, tmp, &la->devices, node) {
		ret = lamparray_configure_device(ldev);
		if (ret)
			lamparray_destroy_device(ldev);
	}

	if (list_empty(&la->devices))
		return ret;

	ret = lamparray_start_holder_tracking(la);
	if (ret) {
		list_for_each_entry_safe(ldev, tmp, &la->devices, node) {
			lamparray_destroy_device(ldev);
		}
		return ret;
	}

	return 0;
}

static void hid_lamparray_plugin_disconnect(struct hid_device *hdev, void *priv)
{
	struct hid_lamparray *la = priv;
	struct lamparray_device *ldev, *tmp;

	if (hid_lamparray_plugin_bound(hdev, la))
		lamparray_stop_holder_tracking(la);

	list_for_each_entry_safe(ldev, tmp, &la->devices, node) {
		lamparray_destroy_device(ldev);
	}

	kfree(la);
}

static struct hid_plugin_lamparray hid_plugin_lamparray;

static void *hid_lamparray_plugin_connect(struct hid_device *hdev)
{
	struct hid_lamparray *la = kzalloc_obj(*la);

	if (!la)
		return ERR_PTR(-ENOMEM);

	la->hdev = hdev;
	INIT_LIST_HEAD(&la->devices);
	la->plugin = &hid_plugin_lamparray;
	return la;
}

static struct hid_plugin_lamparray hid_plugin_lamparray = {
	.hp = {
		.owner = THIS_MODULE,
		.connect = hid_lamparray_plugin_connect,
		.disconnect = hid_lamparray_plugin_disconnect,
		.bound = hid_lamparray_plugin_bound,
	},
	.feature_mapping = __hid_lamparray_feature_mapping,
	.configured = __hid_lamparray_configured,
};
module_hid_plugin(lamparray, HID_PLUGIN_LAMPARRAY, &hid_plugin_lamparray.hp);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Rong Zhang <i@rong.moe>");
MODULE_DESCRIPTION("HID plugin for LampArray application");
