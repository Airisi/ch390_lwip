#ifndef CONTROL_TRANSPORT_H
#define CONTROL_TRANSPORT_H
#include <stdint.h>
#ifndef UART_PRINTF_ENABLE
#define UART_PRINTF_ENABLE 0
#endif
extern uint8_t uart_recv_arr[8], tcp_recv_arr[8], tcp_recv_flag;
extern volatile uint8_t uart_recv_flag, net_mode;
typedef struct {
    uint32_t rx_bytes, frames, rx_overruns, rx_discarded, uart_errors;
    uint32_t tx_errors, tx_bytes, reply_rejected, debug_dropped;
    uint16_t rx_high_water;
} UartTransportDiagnostics;
extern volatile UartTransportDiagnostics uart_diag;
void control_transport_uart_start(void);
void control_transport_poll(void);
int control_transport_write(const uint8_t *data, uint16_t length);
int control_transport_debug_write(const uint8_t *data, uint16_t length);
void tcp_recv_data_process(void);
void uart_recv_data_process(void);
void send_net_mode_ack(void);
void query_net_config(void);
#endif