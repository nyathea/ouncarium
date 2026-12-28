/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OUNCE_LOGCAT_H
#define OUNCE_LOGCAT_H

struct sock;
struct sk_buff;

/* The least level that is shown, or 0. */
extern int ounce_logcat_level;
void ounce_logcat_show(const struct sock *receiver, const struct sk_buff *skb);

#endif
