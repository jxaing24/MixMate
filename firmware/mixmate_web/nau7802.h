#ifndef MIXMATE_NAU7802_H
#define MIXMATE_NAU7802_H
#include <stdbool.h>
#include <stdint.h>
#include "nrf_twi_mngr.h"
bool nau7802_init(const nrf_twi_mngr_t* manager);
bool nau7802_read(int32_t* value);
// 1 = fresh sample, 0 = conversion pending, -1 = bus/read error.
int nau7802_poll(int32_t* value);
bool nau7802_average(int32_t* value, uint8_t samples);
#endif
