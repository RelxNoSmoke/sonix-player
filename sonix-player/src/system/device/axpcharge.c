#include "axpcharge.h"

#include "src/system/core/config.h"
#include "src/system/device/sysinfo.h"

#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define MP2731_NODE "/sys/class/power_supply/mp2731-charger"

bool axpcharge_applies(void) {
	static int answer = -1;
	if (answer < 0) {
		const sysinfo_model_t *model = sysinfo_model();
		answer = model ? model->pmic_charger : access(MP2731_NODE, F_OK) != 0;
	}
	return answer != 0;
}

#ifdef HOST_BUILD

// The simulator has no PMIC: the switches are shown and saved, nothing more.
void axpcharge_set(bool limit_voltage, bool limit_current) {
	(void)limit_voltage;
	(void)limit_current;
}
void axpcharge_tick(void) {}
bool axpcharge_holding(void) { return false; }
bool axpcharge_reg_read(uint8_t reg, uint8_t *value) {
	(void)reg;
	(void)value;
	return false;
}
bool axpcharge_reg_write(uint8_t reg, uint8_t value) {
	(void)reg;
	(void)value;
	return false;
}

#else

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <sys/ioctl.h>

#define AXP_BUS "/dev/i2c-0"
#define AXP_ADDR 0x34

// REG01h[2:0], charging status: 4 is "charge done".
#define AXP_REG_STATUS 0x01
#define AXP_STATUS_DONE 4

// REG16h[2:0], VBUS input current limit: 0=100, 1=500, 2=900, 3=1000,
// 4=1500, 5=2000 mA. axp2101.ko defaults to 500 mA (~2.5-3 W), starving fast
// charging; raise to 1500 mA (7.5 W ceiling) when the 500 mA limit is off.
#define AXP_REG_IIN_LIM 0x16
#define AXP_IIN_MASK 0x07u
#define AXP_IIN_CAP_500 1u
#define AXP_IIN_FAST 4u

// REG62h[4:0], constant charge current: N*25 mA up to 8 (200 mA), then
// 200 + (N-8)*100 mA. 11 is 500 mA, 16 is 1000 mA (AXP2101 hardware max).
// axp2101.ko initializes to 780 mA which rounds down to 700 mA (13).
#define AXP_REG_CURRENT 0x62
#define AXP_CURRENT_MASK 0x1Fu
#define AXP_CURRENT_CAP 11u
#define AXP_CURRENT_FAST 16u

#define USB_IIN_NODE "/sys/class/power_supply/usb/charge_control_limit_max"
#define USB_ICC_NODE "/sys/class/power_supply/usb/constant_charge_current_max"

// REG64h[2:0], charge target voltage: 1 4.00 V, 2 4.10 V, 3 4.20 V, 4 4.35 V,
// 5 4.40 V. The R1's axp2101.sh loads the driver with
// charge_voltage_limit=4400, which the driver writes here at every boot.
#define AXP_REG_VOLTAGE 0x64
#define AXP_VOLTAGE_MASK 0x07u
#define AXP_VOLTAGE_CAP 3u
#define AXP_VOLTAGE_STOCK 5u

// How often the tick re-asserts the switches, and retries after a failure.
#define REASSERT_MS 5000

// The charge current found before the cap first lowered it, kept in the
// config: after a restart with the cap on, the register holds the cap.
#define CURRENT_KEY "axp_charge_current"

static bool configured;
static bool want_voltage, want_current;
static bool holding;
static long long next_ms;

// The voltage to go back to: the register as first found, unless it already
// held the cap, left there by an earlier run.
static uint8_t voltage_stock = AXP_VOLTAGE_STOCK;
static bool voltage_seen;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// One SMBus byte transfer. I2C_SLAVE_FORCE because the PMIC's own driver holds
// the address.
static bool xfer(uint8_t reg, uint8_t *value, bool write) {
	int fd = open(AXP_BUS, O_RDWR);
	if (fd < 0) {
		return false;
	}
	bool ok = false;
	if (ioctl(fd, I2C_SLAVE_FORCE, AXP_ADDR) >= 0) {
		union i2c_smbus_data data;
		data.byte = write ? *value : 0;
		struct i2c_smbus_ioctl_data args = {
			.read_write = write ? I2C_SMBUS_WRITE : I2C_SMBUS_READ,
			.command = reg,
			.size = I2C_SMBUS_BYTE_DATA,
			.data = &data,
		};
		if (ioctl(fd, I2C_SMBUS, &args) >= 0) {
			if (!write) {
				*value = data.byte;
			}
			ok = true;
		}
	}
	close(fd);
	return ok;
}

static bool axp_read(uint8_t reg, uint8_t *value) { return xfer(reg, value, false); }
static bool axp_write(uint8_t reg, uint8_t value) { return xfer(reg, &value, true); }

// Writes `target` into the bits of `mask`, keeping the others, and reads it
// back.
static bool set_field(uint8_t reg, uint8_t mask, uint8_t target) {
	uint8_t v;
	if (!axp_read(reg, &v)) {
		return false;
	}
	if ((v & mask) == target) {
		return true;
	}
	if (!axp_write(reg, (uint8_t)((v & ~mask) | target)) || !axp_read(reg, &v)) {
		return false;
	}
	return (v & mask) == target;
}

static int current_ma(unsigned n) { return n <= 8 ? (int)n * 25 : 200 + ((int)n - 8) * 100; }

static bool apply_voltage(void) {
	uint8_t v;
	if (!axp_read(AXP_REG_VOLTAGE, &v)) {
		return false;
	}
	if (!voltage_seen) {
		voltage_seen = true;
		if ((v & AXP_VOLTAGE_MASK) != AXP_VOLTAGE_CAP) {
			voltage_stock = v & AXP_VOLTAGE_MASK;
		}
	}
	return set_field(AXP_REG_VOLTAGE, AXP_VOLTAGE_MASK, want_voltage ? AXP_VOLTAGE_CAP : voltage_stock);
}

static bool write_sysfs_int(const char *path, int value) {
	int fd = open(path, O_WRONLY);
	if (fd < 0) {
		return false;
	}
	char buf[16];
	int n = snprintf(buf, sizeof(buf), "%d\n", value);
	bool ok = n > 0 && write(fd, buf, (size_t)n) == n;
	close(fd);
	return ok;
}

// Sync axp2101.ko's cached charge/input limits via sysfs once on change (not on
// every 5 s tick, which would keep resetting the driver's PLUG_SETTLE counter).
static void sync_driver_limits(void) {
	write_sysfs_int(USB_IIN_NODE, want_current ? 500 : 1500);
	write_sysfs_int(USB_ICC_NODE, want_current ? 500 : 1000);
}

// On: cap both input limit (REG16h) and battery ICC (REG62h) to 500 mA.
// Off: unlock AXP2101 full rated speed (1500 mA VBUS input limit, 1000 mA ICC)
// so charging matches stock HiBy R1 (5 W+).
static bool apply_current(void) {
	bool ok_iin = set_field(AXP_REG_IIN_LIM, AXP_IIN_MASK, want_current ? AXP_IIN_CAP_500 : AXP_IIN_FAST);
	bool ok_icc = set_field(AXP_REG_CURRENT, AXP_CURRENT_MASK, want_current ? AXP_CURRENT_CAP : AXP_CURRENT_FAST);
	return ok_iin && ok_icc;
}

static bool apply(void) {
	bool ok = apply_voltage();
	ok = apply_current() && ok;

	uint8_t status;
	holding = want_voltage && axp_read(AXP_REG_STATUS, &status) && (status & 7u) == AXP_STATUS_DONE;
	return ok;
}

// What the PMIC holds, once, so the log says what the switches started from.
static void log_first_contact(void) {
	static bool done;
	if (done) {
		return;
	}
	done = true;
	uint8_t volt, cur, iin = 0;
	if (!axp_read(AXP_REG_VOLTAGE, &volt) || !axp_read(AXP_REG_CURRENT, &cur)) {
		printf("axpcharge: the PMIC does not answer on %s at 0x%02x\n", AXP_BUS, AXP_ADDR);
		return;
	}
	axp_read(AXP_REG_IIN_LIM, &iin);
	printf("axpcharge: found REG64h=0x%02x, REG62h=0x%02x (%d mA), REG16h=0x%02x\n", volt, cur,
		   current_ma(cur & AXP_CURRENT_MASK), iin);
}

void axpcharge_set(bool limit_voltage, bool limit_current) {
	if (!axpcharge_applies()) {
		return;
	}
	log_first_contact();
	configured = true;
	want_voltage = limit_voltage;
	want_current = limit_current;
	sync_driver_limits();
	bool ok = apply();
	next_ms = now_ms() + REASSERT_MS;
	printf("axpcharge: charge limit %s, 500 mA limit %s (target %s)%s\n", want_voltage ? "on" : "off",
		   want_current ? "on" : "off", want_current ? "500/500 mA" : "1500/1000 mA",
		   ok ? "" : " (the PMIC did not take it, retrying)");
}

void axpcharge_tick(void) {
	if (!configured || now_ms() < next_ms) {
		return;
	}
	next_ms = now_ms() + REASSERT_MS;
	apply();
}

bool axpcharge_holding(void) { return holding; }

bool axpcharge_reg_read(uint8_t reg, uint8_t *value) { return axp_read(reg, value); }
bool axpcharge_reg_write(uint8_t reg, uint8_t value) { return axp_write(reg, value); }

#endif /* HOST_BUILD */
