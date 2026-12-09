// MixMate dispenser controller for micro:bit V2.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "microbit_v2.h"
#include "nrf.h"
#include "nrf_delay.h"
#include "nrf_gpio.h"
#include "nrf_twi_mngr.h"
#include "nrfx_gpiote.h"
#include "app_error.h"
#include "nau7802.h"
#include "serial_input.h"
#include <stdlib.h>
#include <string.h>

static const uint32_t pump_pin[] = {EDGE_P13, EDGE_P14, EDGE_P15};
static const uint32_t beam_pin[] = {EDGE_P0, EDGE_P1, EDGE_P2};
// Pump order in USB commands: water, coffee, milk.
// Milk density is estimated in g/mL.
static const float density_g_per_ml[] = {1.0f, 1.0f, 1.03f};
static const unsigned pour_order[] = {0, 2, 1};
static const uint8_t beam_to_pump[] = {1, 0, 2};
static const char *const driver_channel[] = {"D1 A/P13", "D1 B/P14", "D2 A/P15"};
NRF_TWI_MNGR_DEF(i2c, 1, 0);

static volatile bool stop_requested;
static volatile bool pump_on;
static volatile bool monitor_b;
static volatile bool manual_active;
// A 235 g reference mass added 103107 counts to the empty tray reading.
static int32_t tare = -553741;
static const float counts_per_gram = 103107.0f / 235.0f;
static bool bowl_zeroed;
static float pending_ml[3];
static bool pending_pour;

typedef struct {
  bool enabled;
  uint32_t last_poll, last_report;
  float recent[3];
  unsigned count, index;
} manual_scale_t;
static void manual_scale_tick(manual_scale_t *state);

static bool pressed(uint32_t pin) {
  return nrf_gpio_pin_read(pin) == 0;
}

static uint32_t now_us(void) {
  NRF_TIMER4->TASKS_CAPTURE[1] = 1;
  return NRF_TIMER4->CC[1];
}

static void pumps_off(void) {
  nrf_gpio_pin_clear(EDGE_P16);
  for (unsigned i = 0; i < 3; i++) nrf_gpio_pin_clear(pump_pin[i]);
  pump_on = false;
}

void serial_stop(void) {
  stop_requested = true;
  pumps_off();
}

// TIMER4 cuts power at the programmed deadline independently of the main loop.
void TIMER4_IRQHandler(void) {
  if (NRF_TIMER4->EVENTS_COMPARE[0]) {
    NRF_TIMER4->EVENTS_COMPARE[0] = 0;
    NRF_TIMER4->INTENCLR = TIMER_INTENCLR_COMPARE0_Msk;
    pumps_off();
  }
}

static void stop_button_event(nrfx_gpiote_pin_t pin, nrf_gpiote_polarity_t edge) {
  (void)pin;
  (void)edge;
  if (monitor_b) {
    stop_requested = true;
    pumps_off();
  }
}

// Any beam change stops a sensor pour, even during an I2C transaction.
static void beam_changed_event(nrfx_gpiote_pin_t pin, nrf_gpiote_polarity_t edge) {
  (void)pin;
  (void)edge;
  if (manual_active && pump_on) pumps_off();
}

static void gpio_timer_init(void) {
  pumps_off();
  nrf_gpio_cfg_output(EDGE_P16);
  for (unsigned i = 0; i < 3; i++) {
    nrf_gpio_cfg_output(pump_pin[i]);
    nrf_gpio_cfg_input(beam_pin[i], NRF_GPIO_PIN_PULLUP);
  }
  nrf_gpio_cfg_input(BTN_A, NRF_GPIO_PIN_PULLUP);
  nrf_gpio_cfg_input(BTN_B, NRF_GPIO_PIN_PULLUP);
  NRF_TIMER4->MODE = TIMER_MODE_MODE_Timer;
  NRF_TIMER4->BITMODE = TIMER_BITMODE_BITMODE_32Bit;
  NRF_TIMER4->PRESCALER = 4;
  NRF_TIMER4->TASKS_CLEAR = 1;
  NRF_TIMER4->TASKS_START = 1;
  NVIC_SetPriority(TIMER4_IRQn, 1);
  NVIC_EnableIRQ(TIMER4_IRQn);
  if (!nrfx_gpiote_is_init()) APP_ERROR_CHECK(nrfx_gpiote_init());
  nrfx_gpiote_in_config_t input = NRFX_GPIOTE_CONFIG_IN_SENSE_HITOLO(true);
  input.pull = NRF_GPIO_PIN_PULLUP;
  APP_ERROR_CHECK(nrfx_gpiote_in_init(BTN_B, &input, stop_button_event));
  nrfx_gpiote_in_event_enable(BTN_B, true);
  nrfx_gpiote_in_config_t beam_input = NRFX_GPIOTE_CONFIG_IN_SENSE_TOGGLE(true);
  beam_input.pull = NRF_GPIO_PIN_PULLUP;
  for (unsigned i = 0; i < 3; i++) {
    APP_ERROR_CHECK(nrfx_gpiote_in_init(beam_pin[i], &beam_input, beam_changed_event));
    nrfx_gpiote_in_event_enable(beam_pin[i], true);
  }
}

static void begin_monitor(void) {
  __disable_irq();
  stop_requested = pressed(BTN_B);
  monitor_b = true;
  __enable_irq();
}

static void end_monitor(void) {
  __disable_irq();
  pumps_off();
  NRF_TIMER4->INTENCLR = TIMER_INTENCLR_COMPARE0_Msk;
  NRF_TIMER4->EVENTS_COMPARE[0] = 0;
  monitor_b = false;
  __enable_irq();
}

static void pump_for(unsigned channel, uint32_t microseconds) {
  __disable_irq();
  pumps_off();
  if (monitor_b && !stop_requested && !pressed(BTN_B)) {
    NRF_TIMER4->CC[0] = now_us() + microseconds;
    NRF_TIMER4->EVENTS_COMPARE[0] = 0;
    NRF_TIMER4->INTENSET = TIMER_INTENSET_COMPARE0_Msk;
    nrf_gpio_pin_set(pump_pin[channel]);
    pump_on = true;
    nrf_gpio_pin_set(EDGE_P16);
  }
  __enable_irq();
}

static bool continue_pumping(void) {
  __disable_irq();
  bool running = pump_on && !stop_requested && !pressed(BTN_B);
  if (running) NRF_TIMER4->CC[0] = now_us() + 1000000u;
  __enable_irq();
  return running;
}

static void wait_release(uint32_t button) {
  for (unsigned quiet = 0; quiet < 4; ) {
    nrf_delay_ms(10);
    quiet = pressed(button) ? 0 : quiet + 1;
  }
}

static uint8_t beam_levels(void) {
  uint8_t bits = 0;
  for (unsigned i = 0; i < 3; i++) bits |= nrf_gpio_pin_read(beam_pin[i]) << i;
  return bits;
}

static bool stable_levels(uint8_t expected, unsigned milliseconds) {
  for (unsigned i = 0; i < milliseconds; i += 5) {
    if (beam_levels() != expected || (monitor_b && (stop_requested || pressed(BTN_A)))) return false;
    nrf_delay_ms(5);
  }
  return true;
}

static void manual_mode(uint8_t apart_levels, bool scale_ready) {
  bool ready = true;
  int last_beams = -1;
  uint32_t last_status = now_us();
  manual_scale_t scale = {.enabled = scale_ready, .last_poll = now_us()};
  bowl_zeroed = false;
  begin_monitor();
  manual_active = true;
  puts("@{\"event\":\"manual_ready\"}");
  if (!scale_ready) puts("@{\"event\":\"manual_scale_unavailable\"}");
  while (!stop_requested && !pressed(BTN_A)) {
    uint8_t levels = beam_levels();
    uint8_t aligned = levels ^ apart_levels;
    if (levels != last_beams || now_us() - last_status >= 1000000u) {
      last_status = now_us();
      printf("@{\"event\":\"manual_status\",\"aligned\":%u}\n", aligned);
      last_beams = levels;
    }
    if (!aligned) {
      if (!ready) ready = stable_levels(apart_levels, 80);
    } else if (ready) {
      ready = false;
      int beam = aligned == 1 ? 0 : aligned == 2 ? 1 : aligned == 4 ? 2 : -1;
      if (beam >= 0 && stable_levels(levels, 50) && !pressed(BTN_A)) {
        unsigned pump = beam_to_pump[beam];
        printf("@{\"event\":\"manual_pump\",\"pump\":%u,\"on\":true}\n", pump+1);
        if (beam_levels() == levels && !pressed(BTN_A)) pump_for(pump, 3000000u);
        while (pump_on && beam_levels() == levels && !pressed(BTN_A)) {
          manual_scale_tick(&scale);
          nrf_delay_ms(3);
        }
        pumps_off();
        printf("@{\"event\":\"manual_pump\",\"pump\":%u,\"on\":false}\n", pump+1);
      }
    }
    manual_scale_tick(&scale);
    nrf_delay_ms(5);
  }
  manual_active = false;
  end_monitor();
  wait_release(BTN_A);
  wait_release(BTN_B);
  serial_input_clear();
  puts("@{\"event\":\"manual_exit\"}");
}

static bool scale_init(void) {
  nrf_drv_twi_config_t cfg = NRF_DRV_TWI_DEFAULT_CONFIG;
  cfg.scl = EDGE_P19;
  cfg.sda = EDGE_P20;
  cfg.frequency = NRF_DRV_TWI_FREQ_100K;
  cfg.interrupt_priority = 2;
  static bool bus_ready;
  if (!bus_ready) bus_ready = nrf_twi_mngr_init(&i2c, &cfg) == NRF_SUCCESS;
  static bool adc_ready;
  if (bus_ready && !adc_ready) adc_ready = nau7802_init(&i2c);
  return adc_ready;
}

typedef struct { int32_t mean, range; } reading_t;

static bool sample_weight(unsigned count, reading_t *reading) {
  int32_t lo = INT32_MAX, hi = INT32_MIN;
  int64_t sum = 0;
  for (unsigned i = 0; i < count; i++) {
    int32_t raw;
    if (stop_requested || !nau7802_read(&raw) || raw <= -8388600 || raw >= 8388600) return false;
    if (raw < lo) lo = raw;
    if (raw > hi) hi = raw;
    sum += raw;
  }
  reading->mean = sum / count;
  reading->range = hi - lo;
  return !stop_requested;
}

static const char *reading_error = "Scale reading failed. Check the scale connection.";

static bool read_grams(float *g) {
  reading_t s;
  int32_t discard;
  reading_error = "Scale reading failed. Check the scale connection.";
  if (stop_requested || !nau7802_read(&discard) || !sample_weight(3, &s)) return false;
  if (s.range > 2*fabsf(counts_per_gram)) {
    reading_error = "Scale readings did not settle after the pump stopped. Check vibration and tubing contact.";
    return false;
  }
  *g = (s.mean - tare) / counts_per_gram;
  return true;
}

static bool settled_grams(float *g) {
  // Motor off: allow vibration and falling drops to settle, with bounded retries.
  for (unsigned attempt = 0; attempt < 4 && !stop_requested; attempt++) {
    nrf_delay_ms(200);
    if (read_grams(g)) return true;
  }
  return false;
}

static float median_grams(float a, float b, float c) {
  return fmaxf(fminf(a, b), fminf(fmaxf(a, b), c));
}

static void manual_scale_tick(manual_scale_t *state) {
  if (!state->enabled || stop_requested || now_us() - state->last_poll < 20000u) return;
  state->last_poll = now_us();
  int32_t raw;
  int result = nau7802_poll(&raw);
  if (result < 0 || (result > 0 && (raw <= -8388600 || raw >= 8388600))) {
    state->enabled = false;
    puts("@{\"event\":\"manual_scale_unavailable\"}");
    return;
  }
  if (result == 0) return;
  float grams = (raw - tare) / counts_per_gram;
  state->recent[state->index] = grams;
  state->index = (state->index + 1) % 3;
  if (state->count < 3) state->count++;
  if (state->count == 3)
    grams = median_grams(state->recent[0], state->recent[1], state->recent[2]);
  if (now_us() - state->last_report >= 200000u) {
    state->last_report = now_us();
    printf("@{\"event\":\"weight\",\"grams\":%.2f}\n", (double)grams);
  }
}

static void report_scale_error(const char *message) {
  printf("@{\"event\":\"error\",\"message\":\"%s\"}\n", message);
}

// During flow, rising weight is expected. Check individual conversions instead
// of requiring the stationary readings used before and after a pour.
static bool read_flow_grams(float *g) {
  int32_t raw;
  if (stop_requested || !nau7802_read(&raw) || raw <= -8388600 || raw >= 8388600) return false;
  *g = (raw - tare) / counts_per_gram;
  return true;
}

static void pour_plan(const float amounts_ml[3]) {
  float total_target = amounts_ml[0] + amounts_ml[1] + amounts_ml[2];
  float completed_ml = 0.0f;
  bowl_zeroed = false;
  float grams;
  begin_monitor();
  if (!read_grams(&grams) || fabsf(grams) > 2.0f) {
    printf("Cannot start: check the scale and put back the same empty bowl.\n");
    puts("@{\"event\":\"error\",\"message\":\"Zero the empty bowl again before pouring.\"}");
    goto done;
  }
  puts("@{\"event\":\"started\"}");
  for (unsigned step = 0; step < 3; step++) {
    const unsigned pump = pour_order[step];
    const float dose_ml = amounts_ml[pump];
    if (dose_ml == 0.0f) continue;
    printf("@{\"event\":\"step_started\",\"pump\":%u,\"step_target\":%.2f}\n",
           pump+1, (double)dose_ml);
    const float target_g = dose_ml * density_g_per_ml[pump];
    const float trim_g = 1.0f * density_g_per_ml[pump];
    const float start_g = grams;
    float checkpoint_g = grams;
    uint32_t started = now_us(), last_gain = started;
    uint32_t last_sample = started;
    float flow_g_per_s = 0.0f;
    bool continuous = target_g > trim_g;
    float recent[3] = {grams, grams, grams};
    unsigned recent_index = 0;
    printf("Pump %u (%s): target %.1f mL / %.2f g. B stops.\n",
           pump+1, driver_channel[pump], (double)dose_ml, (double)target_g);
    if (continuous) pump_for(pump, 1000000u);
    while (grams - start_g < target_g) {
      if (stop_requested) goto done;
      if (now_us() - started > 120000000u || now_us() - last_gain > 8000000u) {
        printf("Stopped: time limit or no weight gain. Check water and prime the inlet.\n");
        puts("@{\"event\":\"error\",\"message\":\"No weight gain. Check the water supply and tubing.\"}");
        goto done;
      }
      float remaining = target_g - (grams - start_g);
      float previous = grams;
      bool valid;
      bool paused_to_check = false;
      if (continuous) {
        float latest;
        valid = read_flow_grams(&latest);
        if (valid) {
          recent[recent_index] = latest;
          recent_index = (recent_index + 1) % 3;
          grams = median_grams(recent[0], recent[1], recent[2]);
        }
        uint32_t sample_time = now_us();
        float seconds = (sample_time - last_sample) / 1000000.0f;
        if (valid && seconds > 0.0f) {
          float measured_flow = fmaxf(0.0f, (grams - previous) / seconds);
          flow_g_per_s = fmaxf(measured_flow, 0.7f * flow_g_per_s);
        }
        last_sample = sample_time;
        // Switch to short additions for the final 1 mL of this ingredient.
        if (valid && target_g - (grams - start_g) <= trim_g) {
          pumps_off();
          continuous = false;
          valid = settled_grams(&grams);
        } else if (valid && !continue_pumping()) {
          if (stop_requested) goto done;
          report_scale_error("Pump watchdog stopped the motor because fresh readings arrived too slowly.");
          goto done;
        }
      } else {
        // Short final additions, scaled to the flow observed in this pour.
        float pulse_s = flow_g_per_s > 0.5f ? remaining / flow_g_per_s * 0.5f : 0.10f;
        pulse_s = fminf(0.18f, fmaxf(0.03f, pulse_s));
        pump_for(pump, (uint32_t)(pulse_s * 1000000.0f));
        while (pump_on) nrf_delay_ms(3);
        if (stop_requested) goto done;
        valid = settled_grams(&grams);
      }
      if (stop_requested) goto done;
      if (!valid || grams < previous - 1.5f || grams - start_g > target_g + 3.0f) {
        pumps_off();
        paused_to_check = true;
        // Verify the weight with the motor off before treating noise as a fault.
        valid = settled_grams(&grams);
        if (stop_requested) goto done;
        if (!valid) { report_scale_error(reading_error); goto done; }
        if (grams < previous - 1.5f) {
          report_scale_error("Weight stayed lower after settling. Check that the bowl and tubes are supported properly.");
          goto done;
        }
        if (grams - start_g > target_g + 3.0f) {
          report_scale_error("Measured water exceeded the target by more than 3 g. Pour stopped.");
          goto done;
        }
      }
      if (paused_to_check && continuous) {
        continuous = target_g - (grams - start_g) > trim_g;
        last_sample = now_us();
        for (unsigned i = 0; i < 3; i++) recent[i] = grams;
        if (continuous) pump_for(pump, 1000000u);
      }
      printf("@{\"event\":\"progress\",\"pump\":%u,\"ml\":%.2f,\"target\":%.2f,\"grams\":%.2f,\"step_ml\":%.2f,\"step_target\":%.2f}\n",
             pump+1, (double)(completed_ml+(grams-start_g)/density_g_per_ml[pump]),
             (double)total_target, (double)grams,
             (double)((grams-start_g)/density_g_per_ml[pump]), (double)dose_ml);
      if (grams > checkpoint_g + 0.4f) {
        checkpoint_g = grams;
        last_gain = now_us();
      }
    }
    pumps_off();
    completed_ml += (grams - start_g) / density_g_per_ml[pump];
    printf("@{\"event\":\"step_complete\",\"pump\":%u,\"ml\":%.2f,\"target\":%.2f}\n",
           pump+1, (double)completed_ml, (double)total_target);
    printf("Pump %u finished: %.2f g, estimated %.1f mL.\n", pump+1,
           (double)(grams-start_g), (double)((grams-start_g)/density_g_per_ml[pump]));
  }
  printf("@{\"event\":\"complete\",\"ml\":%.2f,\"target\":%.2f}\n",
         (double)completed_ml, (double)total_target);
  printf("Pour complete. Bowl reads %.2f g above empty.\n", (double)grams);
done:
  end_monitor();
  if (stop_requested) puts("@{\"event\":\"stopped\"}");
  puts("@{\"event\":\"idle\"}");
  wait_release(BTN_B);
}

static void zero_bowl(void) {
  reading_t empty;
  int32_t discard;
  bowl_zeroed = false;
  if (scale_init() && nau7802_read(&discard) && sample_weight(8, &empty)
      && empty.range <= 2.0f * fabsf(counts_per_gram)) {
    tare = empty.mean;
    bowl_zeroed = true;
    puts("@{\"event\":\"tared\"}");
  } else {
    puts("@{\"event\":\"error\",\"message\":\"Could not zero. Keep the empty bowl still and try again.\"}");
  }
}

static bool valid_plan(const float amounts[3]) {
  float total = 0.0f;
  for (unsigned i = 0; i < 3; i++) {
    if (!isfinite(amounts[i]) || amounts[i] < 0.0f ||
        (amounts[i] > 0.0f && amounts[i] < 5.0f)) return false;
    total += amounts[i];
  }
  return isfinite(total) && total >= 5.0f && total <= 500.0f;
}

static void select_plan(const float amounts[3]) {
  if (!valid_plan(amounts)) {
    report_scale_error("Use 0 or 5-500 mL per ingredient, with 5-500 mL total.");
  } else if (!bowl_zeroed) {
    report_scale_error("Zero the empty cup before starting a drink.");
  } else {
    for (unsigned i = 0; i < 3; i++) pending_ml[i] = amounts[i];
    pending_pour = true;
    printf("@{\"event\":\"confirm\",\"amounts\":[%.2f,%.2f,%.2f],\"target\":%.2f}\n",
           (double)amounts[0], (double)amounts[1], (double)amounts[2],
           (double)(amounts[0]+amounts[1]+amounts[2]));
  }
}

// Commands are newline-terminated. X is also handled immediately in the RX ISR.
static void command(char *line) {
  stop_requested = false;
  if (!strcmp(line, "HELLO") || !strcmp(line, "?")) {
    puts("@{\"event\":\"ready\",\"version\":6}");
    puts("W weighs; T zeros; R <water> <coffee> <milk> selects a drink; P <pump> <mL> selects one pump; Y starts; M enables sensors; X stops.");
  } else if (!strcmp(line, "W")) {
    float grams;
    if (scale_init() && read_grams(&grams))
      printf("@{\"event\":\"weight\",\"grams\":%.2f}\n", (double)grams);
    else report_scale_error("No stable scale reading. Keep the cup still.");
  } else if (!strcmp(line, "T")) {
    zero_bowl();
  } else if (!strcmp(line, "M")) {
    // Initialize the ADC before arming pumps; a missing scale still permits beam control.
    bool scale_ready = scale_init();
    uint8_t apart = beam_levels();
    if (stable_levels(apart, 300)) manual_mode(apart, scale_ready);
    else report_scale_error("Aim all emitters away from their receivers, then enable sensors again.");
  } else if (line[0] == 'R' && line[1] == ' ') {
    float amounts[3];
    char extra;
    if (sscanf(line, "R %f %f %f %c", &amounts[0], &amounts[1], &amounts[2], &extra) == 3)
      select_plan(amounts);
    else report_scale_error("Recipe needs pump 1 water, pump 2 coffee and pump 3 milk amounts.");
  } else if (line[0] == 'P' && line[1] == ' ') {
    unsigned pump;
    float ml;
    char extra;
    if (sscanf(line, "P %u %f %c", &pump, &ml, &extra) != 2 ||
        pump < 1 || pump > 3 || !isfinite(ml) || ml < 5 || ml > 500) {
      report_scale_error("Choose pump 1-3 and an amount between 5 and 500 mL.");
    } else {
      float amounts[3] = {0, 0, 0};
      amounts[pump-1] = ml;
      select_plan(amounts);
    }
  } else {
    report_scale_error("Unknown command. Send ? for help.");
  }
}

int main(void) {
  gpio_timer_init();
  serial_input_init();
  puts("@{\"event\":\"ready\",\"version\":6}");
  char line[64];
  unsigned length = 0;
  bool overflow = false;
  for (;;) {
    int key = serial_input_get();
    if (key < 0) { nrf_delay_ms(2); continue; }
    if (key == '\r' || key == '\n') {
      if (!length && !overflow) continue;
      line[length] = 0;
      if (overflow) {
        pending_pour = false;
        report_scale_error("Command too long.");
      } else if (!strcmp(line, "Y") && pending_pour) {
        pending_pour = false;
        serial_input_clear();
        pour_plan(pending_ml);
        serial_input_clear();
      } else if (!strcmp(line, "X")) {
        pending_pour = false;
        puts("@{\"event\":\"stopped\"}");
      } else {
        pending_pour = false;
        command(line);
      }
      length = 0;
      overflow = false;
    } else if (key >= 32 && key <= 126) {
      if (length < sizeof(line)-1) line[length++] = (char)key;
      else overflow = true;
    }
  }
}
