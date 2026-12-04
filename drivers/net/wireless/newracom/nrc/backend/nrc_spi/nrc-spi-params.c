// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC SPI Module Parameters Implementation
 */

/* Linux kernel headers */
#include <linux/module.h>
#include <linux/stat.h>

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers */
#include "nrc-spi-params.h"

/* SPI Configuration Parameters */
int nrc_spi_bus_num;
module_param_named(spi_bus_num, nrc_spi_bus_num, int, 0600);
MODULE_PARM_DESC(spi_bus_num, "SPI controller bus number");

int nrc_spi_cs_num;
module_param_named(spi_cs_num, nrc_spi_cs_num, int, 0600);
MODULE_PARM_DESC(spi_cs_num, "SPI chip select number");

int nrc_spi_gpio_irq = -1;
module_param_named(spi_gpio_irq, nrc_spi_gpio_irq, int, 0600);
MODULE_PARM_DESC(spi_gpio_irq, "SPI gpio irq");

int nrc_spi_reset_gpio = -1;
module_param_named(spi_reset_gpio, nrc_spi_reset_gpio, int, 0600);
MODULE_PARM_DESC(
	spi_reset_gpio,
	"HW reset GPIO number, used only when DT reset-gpios is absent (-1=disabled/soft-reset)");

int nrc_spi_polling_interval;
module_param_named(spi_polling_interval, nrc_spi_polling_interval, int, 0600);
MODULE_PARM_DESC(spi_polling_interval, "SPI polling interval (msec)");

/* C-SPI clock in Hz (spi_board_info.max_speed_hz) */
int nrc_hifspeed = (20 * 1000 * 1000);
module_param_named(hifspeed, nrc_hifspeed, int, 0600);
MODULE_PARM_DESC(hifspeed, "HIF port speed");

/*
 * gpio for power save (default Host_output(GP20) --> Target_input(GP11))
 */
int nrc_power_save_gpio[3] = {
	20, 11,
	1}; /* HOST_GPIO_FOR_TARGET_WAKEUP, TARGET_GPIO_FOR_WAKEUP, TARGET_WAKEUP_ACTIVE_HIGH */
module_param_array_named(power_save_gpio, nrc_power_save_gpio, int, NULL, 0600);
MODULE_PARM_DESC(power_save_gpio, "gpio for power save");

/* SPI-specific parameters only - power management and board data are handled by HAL layer */

/**
 * nrc_spi_params_init - Initialize SPI parameters with default values
 */
void nrc_spi_params_init(void)
{
	/* Set default values if not specified */
	// if (spi_gpio_irq == -1) {
	// 	ERR("SPI: Using default GPIO IRQ configuration");
	// }
}
