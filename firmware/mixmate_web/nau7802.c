// Original C bench driver based on NAU7802 datasheet rev 1.7.
// Register configuration cross-checked against Adafruit_NAU7802 (BSD).
#include "nau7802.h"
#include "nrf_delay.h"
#include "nrf.h"

static const nrf_twi_mngr_t* bus;
#define ADDRESS 0x2A

// TIMER4 runs at 1 MHz. A wedged bus resets into the idle controller.
// Continuous pours also have a separate one-second hardware pump deadline.
static uint32_t started_us;
static uint32_t clock_us(void) {
  NRF_TIMER4->TASKS_CAPTURE[3] = 1;
  return NRF_TIMER4->CC[3];
}
static void check_bus_deadline(void) {
  if (clock_us() - started_us >= 200000u) NVIC_SystemReset();
}

static bool read_regs(uint8_t reg, uint8_t* bytes, uint8_t count) {
  const nrf_twi_mngr_transfer_t transfers[] = {
    NRF_TWI_MNGR_WRITE(ADDRESS, &reg, 1, NRF_TWI_MNGR_NO_STOP),
    NRF_TWI_MNGR_READ(ADDRESS, bytes, count, 0)
  };
  started_us = clock_us();
  return nrf_twi_mngr_perform(bus, NULL, transfers, 2, check_bus_deadline) == NRF_SUCCESS;
}

static bool write_reg(uint8_t reg, uint8_t value) {
  uint8_t data[2] = {reg, value};
  const nrf_twi_mngr_transfer_t transfer = NRF_TWI_MNGR_WRITE(ADDRESS, data, 2, 0);
  started_us = clock_us();
  return nrf_twi_mngr_perform(bus, NULL, &transfer, 1, check_bus_deadline) == NRF_SUCCESS;
}

static bool update(uint8_t reg, uint8_t mask, uint8_t value) {
  uint8_t old;
  return read_regs(reg, &old, 1) && write_reg(reg, (old & ~mask) | (value & mask));
}

int nau7802_poll(int32_t* value) {
  if (!value || !bus) return -1;
  uint8_t status;
  if (!read_regs(0x00, &status, 1)) return -1;
  if (!(status & (1u << 5))) return 0;
  uint8_t data[3];
  if (!read_regs(0x12, data, 3)) return -1;
  uint32_t u = ((uint32_t)data[0] << 16) | ((uint32_t)data[1] << 8) | data[2];
  *value = (u & 0x800000u) ? (int32_t)u - 16777216 : (int32_t)u;
  return 1;
}

bool nau7802_read(int32_t* value) {
  for (int i = 0; i < 500; i++) {
    int result = nau7802_poll(value);
    if (result != 0) return result > 0;
    nrf_delay_ms(1);
  }
  return false;
}

bool nau7802_average(int32_t* value, uint8_t count) {
  if (!value || count == 0) return false;
  int64_t sum = 0;
  for (uint8_t i = 0; i < count; i++) {
    int32_t next;
    if (!nau7802_read(&next)) return false;
    sum += next;
  }
  *value = (int32_t)(sum / count);
  return true;
}

bool nau7802_init(const nrf_twi_mngr_t* manager) {
  bus = manager;
  uint8_t status;
  if (!bus || !write_reg(0x00, 0x01)) return false; // Reset.
  nrf_delay_ms(10);
  if (!write_reg(0x00, 0x06)) return false; // Digital + analog power.
  nrf_delay_ms(600);
  if (!read_regs(0x00, &status, 1) || !(status & 0x08)) return false;
  if (!read_regs(0x1F, &status, 1) || (status & 0x0F) != 0x0F) return false;
  // 2.4 V excitation (not 3.3 V on a 3 V supply), gain 128, channel A, 10 SPS.
  if (!write_reg(0x01, 0x3F) || !write_reg(0x02, 0x00)) return false;
  if (!update(0x00, 0x90, 0x90)) return false; // Internal LDO + conversions.
  if (!update(0x15, 0x30, 0x30) || !update(0x1B, 0x40, 0x00)) return false;
  nrf_delay_ms(600);
  int32_t discard;
  for (int i = 0; i < 10; i++) if (!nau7802_read(&discard)) return false;
  if (!update(0x02, 0x07, 0x04)) return false; // Internal offset calibration.
  for (int i = 0; i < 2000; i++) {
    if (!read_regs(0x02, &status, 1)) return false;
    if (!(status & 0x04)) {
      if (status & 0x08) return false;
      for (int j = 0; j < 5; j++) if (!nau7802_read(&discard)) return false;
      return true;
    }
    nrf_delay_ms(1);
  }
  return false;
}
