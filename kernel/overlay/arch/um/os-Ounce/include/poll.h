/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <uml_ounce_host.h>
#define POLLIN 1
#define POLLPRI 2
#define POLLOUT 4
#define POLLERR 8
#define POLLHUP 16
#define pollfd ounce_pollfd
#define poll(fds, count, timeout) ounce_poll(fds, count, timeout)
