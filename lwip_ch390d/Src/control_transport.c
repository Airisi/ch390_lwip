/* USART1 IRQ queues bytes; only foreground parsing writes the command array. */
#include "control_transport.h"
#include "usart.h"
#include <string.h>
#define RX_SIZE 2048U
#define TX_SIZE 256U
#define REPLY_RESERVE 32U
#define TX_TIMEOUT_MS 100U
static uint8_t rx_ring[RX_SIZE], frame[8], tx_ring[TX_SIZE], tx_packet[64], rx_byte;
static volatile uint16_t rx_head, rx_tail, tx_head, tx_tail, tx_length;
static volatile uint8_t frame_used, rx_discarding, rx_rearm_pending, tx_active;
static uint32_t tx_started;
uint8_t uart_recv_arr[8];
volatile uint8_t uart_recv_flag;
volatile UartTransportDiagnostics uart_diag;
static uint32_t irq_save(void) { uint32_t mask=__get_PRIMASK(); __disable_irq(); return mask; }
static void irq_restore(uint32_t mask) { __set_PRIMASK(mask); }
static void rearm_rx(void)
{
    if (rx_rearm_pending && huart1.RxState == HAL_UART_STATE_READY &&
        HAL_UART_Receive_IT(&huart1, &rx_byte, 1) == HAL_OK) { rx_rearm_pending=0; }
}
void control_transport_uart_start(void)
{
    uint32_t mask=irq_save();
    rx_head=rx_tail=tx_head=tx_tail=tx_length=0;
    frame_used=rx_discarding=tx_active=uart_recv_flag=0;
    rx_rearm_pending=1;
    rearm_rx();
    irq_restore(mask);
}
void HAL_UART_RxCpltCallback(UART_HandleTypeDef *uart)
{
    uint32_t mask;
    uint16_t used;
    if (uart->Instance != USART1) { return; }
    mask=irq_save();
    used=(uint16_t)(rx_head-rx_tail);
    ++uart_diag.rx_bytes;
    if (rx_discarding || used == RX_SIZE) {
        if (!rx_discarding) { ++uart_diag.rx_overruns; }
        rx_discarding=1;
        ++uart_diag.rx_discarded;
    } else {
        rx_ring[rx_head & (RX_SIZE-1U)]=rx_byte;
        __DMB();
        ++rx_head;
        if (++used > uart_diag.rx_high_water) { uart_diag.rx_high_water=used; }
    }
    rx_rearm_pending=1;
    rearm_rx();
    irq_restore(mask);
}
void HAL_UART_ErrorCallback(UART_HandleTypeDef *uart)
{
    uint32_t mask;
    if (uart->Instance != USART1) { return; }
    mask=irq_save();
    ++uart_diag.uart_errors;
    /* A physical byte error invalidates pending data; never splice across it. */
    uart_diag.rx_discarded+=(uint16_t)(rx_head-rx_tail)+frame_used;
    rx_tail=rx_head;
    frame_used=rx_discarding=0;
    rx_rearm_pending=1;
    rearm_rx();
    /* RX errors must not invalidate an unrelated in-flight TX buffer. */
    irq_restore(mask);
}
void HAL_UART_TxCpltCallback(UART_HandleTypeDef *uart)
{
    if (uart->Instance == USART1 && tx_active) {
        tx_tail+=tx_length;
        uart_diag.tx_bytes+=tx_length;
        tx_length=0;
        tx_active=0;
    }
}
/* Called with IRQs masked. A bounded queue cannot stop an unflow-controlled host. */
static int next_frame(void)
{
    unsigned budget=16; /* Keep the IRQ-masked scan short even for noise. */
    while (rx_tail != rx_head && budget-- != 0) {
        uint8_t byte=rx_ring[rx_tail++ & (RX_SIZE-1U)];
        if (!frame_used && byte != 0xFE) { continue; }
        frame[frame_used++]=byte;
        if (frame_used == 8U) {
            if (frame[7] == 0xFF) {
                memcpy(uart_recv_arr,frame,8);
                frame_used=0;
                ++uart_diag.frames;
                return 1;
            } else {
                uint8_t next=1;
                while (next < 8U && frame[next] != 0xFE) { ++next; }
                frame_used=(uint8_t)(8U-next);
                memmove(frame,frame+next,frame_used);
            }
        }
    }
    if (rx_tail == rx_head && rx_discarding) { frame_used=0;rx_discarding=0; }
    return 0;
}
static int enqueue(const uint8_t *data,uint16_t length,uint16_t reserve)
{
    uint16_t i,free=TX_SIZE-(uint16_t)(tx_head-tx_tail);
    if (length>free || free-length<reserve) { return 0; }
    for (i=0;i<length;++i) { tx_ring[tx_head++ & (TX_SIZE-1U)]=data[i]; }
    return 1;
}
int control_transport_write(const uint8_t *data,uint16_t length)
{
    uint32_t mask=irq_save();
    int accepted=enqueue(data,length,0);
    if (!accepted) { ++uart_diag.reply_rejected; }
    irq_restore(mask);
    return accepted;
}
int control_transport_debug_write(const uint8_t *data,uint16_t length)
{
    uint32_t mask=irq_save();
    int accepted=enqueue(data,length,REPLY_RESERVE);
    if (!accepted) { uart_diag.debug_dropped+=length; }
    irq_restore(mask);
    return accepted;
}
static void flush_tx(void)
{
    uint32_t mask=irq_save();
    if (tx_active && (uint32_t)(HAL_GetTick()-tx_started)>=TX_TIMEOUT_MS) {
        /* Physical TX failure: bound the wait; do not retry a partial packet. */
        (void)HAL_UART_AbortTransmit(&huart1);
        tx_tail+=tx_length;
        tx_length=0;tx_active=0;
        ++uart_diag.tx_errors;
    }
    if (!tx_active && tx_head != tx_tail) {
        uint16_t i,length=(uint16_t)(tx_head-tx_tail);
        if (length>sizeof(tx_packet)) { length=sizeof(tx_packet); }
        for (i=0;i<length;++i) { tx_packet[i]=tx_ring[(tx_tail+i)&(TX_SIZE-1U)]; }
        tx_length=length;
        tx_active=1;
        tx_started=HAL_GetTick();
        if (HAL_UART_Transmit_IT(&huart1,tx_packet,length)!=HAL_OK) {
            tx_active=0;tx_length=0;
            ++uart_diag.tx_errors;
        }
    }
    irq_restore(mask);
}
void control_transport_poll(void)
{
    uint32_t mask;
    int ready=0;
    flush_tx();
    mask=irq_save();
    rearm_rx();
    if (TX_SIZE-(uint16_t)(tx_head-tx_tail)>=REPLY_RESERVE) {
        ready=next_frame();
        if (ready) { uart_recv_flag=1; }
    }
    irq_restore(mask);
    if (ready) { uart_recv_data_process();uart_recv_flag=0; }
    flush_tx();
}