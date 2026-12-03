#pragma once

#include "lp_core_i2c.h"
#include "ulp_lp_core.h"
#include "usb_watch.h"

extern const uint8_t usbWatchStart[] asm("_binary_usb_watch_bin_start");
extern const uint8_t usbWatchEnd[] asm("_binary_usb_watch_bin_end");

static void stopUsbPowerWatch() {
   ulp_lp_core_stop();
   rtc_gpio_deinit(LP_I2C_SDA_IO);
   rtc_gpio_deinit(LP_I2C_SCL_IO);
}

static void startUsbPowerWatch(bool waitingForUsb) {
   lp_core_i2c_cfg_t bus{};
   bus.i2c_pin_cfg.sda_io_num = LP_I2C_SDA_IO;
   bus.i2c_pin_cfg.scl_io_num = LP_I2C_SCL_IO;
   bus.i2c_timing_cfg.clk_speed_hz = 100000;
   bus.i2c_src_clk = LP_I2C_SCLK_LP_FAST;
   ulp_lp_core_cfg_t poll{};
   poll.wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_LP_TIMER;
   poll.lp_timer_sleep_duration_us = 10000000;
   esp_err_t result = ulp_lp_core_load_binary(usbWatchStart, usbWatchEnd - usbWatchStart);
   if (result == ESP_OK) result = lp_core_i2c_master_init(LP_I2C_NUM_0, &bus);
   if (result == ESP_OK) result = esp_sleep_enable_ulp_wakeup();
   if (result == ESP_OK) {
      ulp_saw_power_loss = waitingForUsb;
      result = ulp_lp_core_run(&poll);
   }
   if (result != ESP_OK) {
      Serial.printf("[SLEEP] USB power watch unavailable: %s\n", esp_err_to_name(result));
      Serial.flush();
   }
}
