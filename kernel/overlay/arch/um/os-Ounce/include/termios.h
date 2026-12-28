/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
/* No descriptor of the host is a terminal here (isatty() in unistd.h), so the
 * shared channel drivers never get as far as these. */
#define TCSADRAIN 1
#define TCSAFLUSH 2
#define VINTR 0
#define VQUIT 1
#define VSUSP 2
#define ECHO 8
#define OPOST 1
struct termios {
	unsigned int c_iflag, c_oflag, c_cflag, c_lflag;
	unsigned char c_cc[20];
};
static inline int tcgetattr(int fd, struct termios *terminal)
{
	(void)fd;
	*terminal = (struct termios){ 0 };
	return 0;
}
static inline int tcsetattr(int fd, int when, const struct termios *terminal)
{
	(void)fd;
	(void)when;
	(void)terminal;
	return 0;
}
