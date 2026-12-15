#ifndef _FINGERPRINT_COMMON_H_
#define _FINGERPRINT_COMMON_H_

#include <linux/pm_qos.h>
#include <linux/types.h>
#include <linux/workqueue.h>
#include <linux/timer.h>
#include <linux/device.h>

/* Mainline port: vendor PM-QoS boost / debug-timer / TZ-boost hooks
 * dropped; spi clock control is owned by the SPI controller driver.
 */
struct boosting_config {
	unsigned int min_cpufreq_limit;
	struct pm_qos_request pm_qos;
};

struct spi_clk_setting {
	bool enabled_clk;
	u32 spi_speed;
};

struct debug_logger {
	struct work_struct work_debug;
	struct workqueue_struct *wq_dbg;
	struct timer_list dbg_timer;
	struct device *dev;
};

void set_sensor_type(const int type_value, int *sensortype);

#endif /* _FINGERPRINT_COMMON_H_ */
