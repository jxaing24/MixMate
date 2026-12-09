#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "nrf_drv_uart.h"
#include "nrf_delay.h"
#include "app_error.h"
#include "serial_input.h"

extern nrf_drv_uart_t m_uart;
extern void serial_stop(void);
static volatile unsigned head, tail;
static uint8_t queue[256], rx_byte;
static volatile bool tx_done;
static bool initialized;

static void uart_event(nrf_drv_uart_event_t *event, void *context) {
  (void)context;
  if (event->type == NRF_DRV_UART_EVT_TX_DONE) {
    tx_done = true;
    return;
  }
  if (event->type == NRF_DRV_UART_EVT_RX_DONE) {
    if (rx_byte == 'X' || rx_byte == 'x') serial_stop();
    unsigned next = (head + 1) % sizeof(queue);
    if (next != tail) { queue[head] = rx_byte; head = next; }
    else serial_stop();
  }
  if (event->type == NRF_DRV_UART_EVT_ERROR) serial_stop();
  (void)nrf_drv_uart_rx(&m_uart, &rx_byte, 1);
}

void serial_input_init(void) {
  nrf_drv_uart_uninit(&m_uart);
  nrf_drv_uart_config_t cfg = NRF_DRV_UART_DEFAULT_CONFIG;
  cfg.pseltxd = 6;
  cfg.pselrxd = 40;
  cfg.baudrate = NRF_UART_BAUDRATE_38400;
  cfg.interrupt_priority = 3;
  cfg.use_easy_dma = false;
  APP_ERROR_CHECK(nrf_drv_uart_init(&m_uart, &cfg, uart_event));
  initialized = true;
  APP_ERROR_CHECK(nrf_drv_uart_rx(&m_uart, &rx_byte, 1));
}

int serial_input_get(void) {
  if (head == tail) return -1;
  int key = queue[tail];
  tail = (tail + 1) % sizeof(queue);
  return key >= 'a' && key <= 'z' ? key - 'a' + 'A' : key;
}

void serial_input_clear(void) { tail = head; }

int __real__write(int file, const char *data, int length);
int __wrap__write(int file, const char *data, int length) {
  char buffer[128];
  int sent = 0;
  while (sent < length) {
    int n = length - sent;
    if (n > (int)sizeof(buffer)) n = sizeof(buffer);
    memcpy(buffer, data + sent, n);
    if (initialized) {
      tx_done = false;
      if (nrf_drv_uart_tx(&m_uart, (uint8_t *)buffer, n) != NRF_SUCCESS) return sent;
      while (!tx_done) { }
    } else {
      if (__real__write(file, buffer, n) <= 0) return sent;
    }
    sent += n;
  }
  return sent;
}
