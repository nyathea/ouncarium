/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#define TIOCGWINSZ 0x5413
#define TIOCSCTTY 0x540e
struct winsize {
	unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel;
};
static inline int ioctl(int fd, unsigned long command, ...)
{
	(void)fd;
	(void)command;
	return -1;
}
