/*
 * Copyright (C) 2012-2017 Samsung Electronics, Inc.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/module.h>

#include "tzdev_internal.h"
#include "core/iwsock.h"
#include "core/ree_time.h"
#include "core/subsystem.h"

MODULE_AUTHOR("Konstantin Karasev");
MODULE_DESCRIPTION("REE Time service");
MODULE_LICENSE("GPL");

#define TZ_REE_TIME_SOCK_NAME	"ree_time_socket"

#define ERR(...)		pr_alert("REE_TIME ERR : " __VA_ARGS__)

static struct task_struct *ree_time_kthread;

static int tz_ree_time_kthread(void *data)
{
	struct sock_desc *ree_time_listen;
	struct sock_desc *ree_time_conn;
	ssize_t len;
	int req;
	int ret;
	struct timespec64 ts;
	struct tz_ree_time ree_time;

	(void)data;

	/* Create socket */
	ree_time_listen = tz_iwsock_socket(1, TZ_NON_INTERRUPTIBLE);
	if (IS_ERR(ree_time_listen))
		return PTR_ERR(ree_time_listen);

	ret = tz_iwsock_listen(ree_time_listen, TZ_REE_TIME_SOCK_NAME);
	if (ret)
		goto out;

	while (!kthread_should_stop()) {
		/* Accept connection */
		ree_time_conn = tz_iwsock_accept(ree_time_listen);
		if (IS_ERR(ree_time_conn)) {
			ret = PTR_ERR(ree_time_conn);
			goto out;
		}

		pr_info("REE_TIME SWd connected\n");
		/* Push correct time repeatedly: at accept time the
		 * system clock may not be set from RTC yet (sec=0),
		 * and EL3 needs a valid time for cert checks. */
		{
			int i;
			for (i = 0; i < 12; i++) {
				ktime_get_real_ts64(&ts);
				if (ts.tv_sec < 1700000000) {
					msleep(1000);
					continue;
				}
				ree_time.sec = ts.tv_sec;
				ree_time.nsec = ts.tv_nsec;
				len = tz_iwsock_write(ree_time_conn, &ree_time, sizeof(ree_time), 0);
				pr_info("REE_TIME push %d sec=%lld len=%zd\n", i, (long long)ts.tv_sec, len);
				if (len != sizeof(ree_time))
					break;
				msleep(5000);
			}
		}

		/* Process REE time requests from SWd */
		while (!kthread_should_stop()) {
			if ((len = tz_iwsock_read(ree_time_conn, &req,
							sizeof(req), 0))
					!= sizeof(req)) {
				ERR("failed to fetch request, err = %zd\n", len);
				break;
			}

			ktime_get_real_ts64(&ts);
			pr_info("REE_TIME req -> sec=%lld nsec=%ld\n", (long long)ts.tv_sec, ts.tv_nsec);
			ree_time.sec = ts.tv_sec;
			ree_time.nsec = ts.tv_nsec;
			if ((len = tz_iwsock_write(ree_time_conn, &ree_time,
							sizeof(ree_time), 0))
					!= sizeof(ree_time)) {
				ERR("failed to send time, err = %zd\n", len);
				break;
			}
		}
		tz_iwsock_release(ree_time_conn);
	}
out:
	tz_iwsock_release(ree_time_listen);

	return ret;
}

int tz_ree_time_init(void)
{
	ree_time_kthread = kthread_run(tz_ree_time_kthread, NULL, "ree_time");
	if (IS_ERR(ree_time_kthread))
		return PTR_ERR(ree_time_kthread);

	return 0;
}

void tz_ree_time_fini(void)
{
	kthread_stop(ree_time_kthread);
}

tzdev_initcall(tz_ree_time_init);
tzdev_exitcall(tz_ree_time_fini);
