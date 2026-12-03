#include "ulp_lp_core_utils.h"
#include "../src/usb_power_status.h"
#include "ulp_lp_core_i2c.h"

// Retained between timer ticks. Require an outage before waking the panel.
volatile uint32_t saw_power_loss;

int main(void) {
    uint8_t reg = FUSB_STATUS;
    uint8_t status;
    if (lp_core_i2c_master_write_read_device(LP_I2C_NUM_0, USBC_ADDR, &reg, 1, &status, 1, 5000) == ESP_OK) {
        if (!validVbus(status)) {
            saw_power_loss = 1;
        } else if (saw_power_loss) {
            ulp_lp_core_wakeup_main_processor();
        }
    }
    return 0;
}
