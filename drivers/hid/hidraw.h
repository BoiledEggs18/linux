/* SPDX-License-Identifier: GPL-2.0-only */
/*
 *  Copyright (c) 2007 Jiri Kosina
 */
#ifndef _HIDRAW_H
#define _HIDRAW_H

#include <linux/errno.h>

struct hid_device;

struct hidraw {
	unsigned int minor;
	int exist;
	int open;
	wait_queue_head_t wait;
	struct hid_device *hid;
	struct device *dev;
	spinlock_t list_lock;
	struct list_head list;
	struct rcu_head rcu;
};

struct hidraw_report {
	__u8 *value;
	int len;
};

struct hidraw_list {
	struct hidraw_report buffer[HID_MAX_BUFFER_SIZE];
	int head;
	int tail;
	struct fasync_struct *fasync;
	struct hidraw *hidraw;
	struct list_head node;
	struct mutex read_mutex;
	bool revoked;
};

enum hidraw_event_id {
	/* Report IDs: 0-255 */

	HIDRAW_EVENT_OPEN = HID_MAX_IDS,
	HIDRAW_EVENT_RELEASE,
	HIDRAW_EVENT_REVOKE,

	HIDRAW_EVENT_MAX_IDS,
};

/**
 * struct hidraw_event - hidraw snoop event
 * @source: event source id
 * @id: event id
 * @report_type: report type of a SET_REPORT event
 * @buf: report buffer of a SET_REPORT event
 * @size: size of @buf
 *
 * Note: GET_REPORT or other events are not snooped.
 */
struct hidraw_event {
	unsigned long source;
	enum hidraw_event_id id;
	enum hid_report_type report_type;
	const u8 *buf;
	size_t size;
};

/**
 * struct hidraw_snoop_ops - declare an hidraw snoop client
 * @event_mask: bitmap of events to be snooped
 * @snoop: called on selected events
 * @data: passed to @snoop
 */
struct hidraw_snoop_ops {
	DECLARE_BITMAP(event_mask, HIDRAW_EVENT_MAX_IDS);
	void (*snoop)(struct hid_device *hid, const struct hidraw_event *event, void *data);
	void *data;

	/* Private fields. */
	struct list_head node;
};

#ifdef CONFIG_HIDRAW
int hidraw_init(void);
void hidraw_exit(void);
int hidraw_report_event(struct hid_device *, u8 *, int);
int hidraw_connect(struct hid_device *);
void hidraw_disconnect(struct hid_device *);
int hidraw_instance(const struct hid_device *hdev);
#else
static inline int hidraw_init(void) { return 0; }
static inline void hidraw_exit(void) { }
static inline int hidraw_report_event(struct hid_device *hid, u8 *data, int len) { return 0; }
static inline int hidraw_connect(struct hid_device *hid) { return -1; }
static inline void hidraw_disconnect(struct hid_device *hid) { }
static inline int hidraw_instance(const struct hid_device *hdev) { return -ENODEV; }
#endif

#ifdef CONFIG_HIDRAW_SNOOP
int hidraw_snoop_register(struct hid_device *hid, struct hidraw_snoop_ops *ops);
void hidraw_snoop_unregister(struct hid_device *hid, struct hidraw_snoop_ops *ops);
#else /* !CONFIG_HIDRAW_SNOOP */
static inline int hidraw_snoop_register(struct hid_device *hid, struct hidraw_snoop_ops *ops)
{
	return -EOPNOTSUPP;
}
static inline void hidraw_snoop_unregister(struct hid_device *hid, struct hidraw_snoop_ops *ops) { }
#endif /* CONFIG_HIDRAW_SNOOP */

#endif
