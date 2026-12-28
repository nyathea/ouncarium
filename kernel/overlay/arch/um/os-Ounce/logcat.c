// SPDX-License-Identifier: GPL-2.0
/*
 * Shows Android's log on the host's console, without a shell in the guest.
 *
 * Every program of Android sends its messages as datagrams to the log daemon's
 * socket. "logcat=LEVEL" on the kernel's command line writes those of at least
 * that level (V, D, I, W, E or F) to the console on their way there.
 */
#include <linux/ctype.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <net/af_unix.h>
#include "logcat.h"

void ounce_console(const void *text, unsigned long length);

static const char levels[] = "??VDIWEF";
int ounce_logcat_level __read_mostly;

/* What liblog puts before a message. */
struct log_header {
	u8 buffer;
	u16 thread;
	u32 seconds;
	u32 nanoseconds;
	u8 level;
} __packed;

/* Of the log's buffers, the ones that hold text: main, radio, system, crash. */
#define TEXT_BUFFERS (BIT(0) | BIT(1) | BIT(3) | BIT(4))

void ounce_logcat_show(const struct sock *receiver, const struct sk_buff *skb)
{
	static DEFINE_SPINLOCK(lock);
	static char message[4096], line[4096 + 128];
	struct log_header header;
	struct dentry *socket = unix_sk(receiver)->path.dentry;
	const char *tag = message, *text;
	unsigned int length, start;

	if (!socket || strcmp(socket->d_name.name, "logdw") ||
	    skb->len <= sizeof(header) ||
	    skb_copy_bits(skb, 0, &header, sizeof(header)) ||
	    header.buffer > 7 || !(BIT(header.buffer) & TEXT_BUFFERS) ||
	    header.level < ounce_logcat_level || header.level >= sizeof(levels) - 1)
		return;
	length = min_t(unsigned int, skb->len - sizeof(header),
		       sizeof(message) - 1);
	spin_lock(&lock);
	if (skb_copy_bits(skb, sizeof(header), message, length))
		goto out;
	message[length] = '\0';
	text = tag + strlen(tag) + 1;
	if (text >= message + length)
		text = "";
	/* A message of several lines gets its tag on each. */
	while (*text) {
		start = strcspn(text, "\n");
		length = scnprintf(line, sizeof(line), "%c %s(%d): %.*s\n",
				   levels[header.level], tag, current->tgid,
				   (int)start, text);
		ounce_console(line, length);
		text += start + (text[start] != '\0');
	}
out:
	spin_unlock(&lock);
}

static int __init logcat_setup(char *value)
{
	const char *level = strchr(levels + 2, toupper(*value));

	if (*value && level)
		ounce_logcat_level = level - levels;
	return 1;
}
__setup("logcat=", logcat_setup);
