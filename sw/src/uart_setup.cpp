/**
 * Software Defined Repeater Controller
 * Copyright (C) 2025, Bruce MacKinnon KC1FSZ
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include <cstdio>
#include <cstring>
#include <cmath>

#include <functional>
#include <iostream>

// Pico Stuff
#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/i2c.h"
#include "hardware/irq.h"
#include "hardware/sync.h"

#include "kc1fsz-tools/Common.h"

#include "DigitalAudioPortRxHandler.h"
#include "uart_setup.h"

using namespace std;

unsigned RxFrameCount = 0;

namespace kc1fsz {

#define NETWORK_BAUD (460800)

#define UART_RX_BUF_SIZE 512
#define UART_RX_BUF_BITS (9)
// This is one more bit since the counter gets to 1000..00
#define UART_RX_BUF_MASK_COUNT (0b1111111111)
#define UART_RX_BUF_MASK (0b111111111)

#define UART_TX_BUF_SIZE 512
#define UART_TX_BUF_BITS (9)
// This is one more bit since the counter gets to 1000..00
#define UART_TX_BUF_MASK_COUNT (0b1111111111)
#define UART_TX_BUF_MASK (0b111111111)

static bool enabled = false;

// Receive Related:

static uint dma_ch_rx = 0;

// This buffer is used with the DMA ring feature so it needs to be power-of-two
// aligned.
static uint8_t __attribute__((aligned(UART_RX_BUF_SIZE))) rx_buf[UART_RX_BUF_SIZE];
static DigitalAudioPortRxHandler rxBufHandler(rx_buf, UART_RX_BUF_SIZE);

// Transmit Related:

static uint dma_ch_tx = 0;
// This buffer is used with the DMA ring feature so it needs to be power-of-two
// aligned.
static uint8_t __attribute__((aligned(UART_TX_BUF_SIZE))) TxBuf[UART_TX_BUF_SIZE];
static unsigned TxBufRdPtr = 0;
static unsigned TxBufWrPtr = 0;
static unsigned TxBufLen = 0;
static bool TxDmaInProcess = false;
static unsigned TxDmaLength = 0;

static unsigned TxBufOverflow = 0;
static unsigned OverlapSendDiscardedCount = 0;

/*
// THIS IS THE SETUP FOR DIGITAL-2 (2025-05 B) 
// -------------------------------------------
#define STREAMING_UART (uart0)
#define STREAMING_PIN_TX (0)
#define STREAMING_PIN_RX (1)
#define STREAMING_DREQ_TX (DREQ_UART0_TX)
#define STREAMING_DREQ_RX (DREQ_UART10_RX)
*/

// THIS IS THE SETUP FOR DIGITAL-3 (2026-01) 
// -------------------------------------------
#define STREAMING_UART (uart1)
#define STREAMING_PIN_TX (4)
#define STREAMING_PIN_RX (5)
#define STREAMING_DREQ_TX (DREQ_UART1_TX)
#define STREAMING_DREQ_RX (DREQ_UART1_RX)

void streaming_uart_setup() {

    uart_init(STREAMING_UART, NETWORK_BAUD);
    gpio_set_function(STREAMING_PIN_TX, GPIO_FUNC_UART);
    gpio_set_function(STREAMING_PIN_RX, GPIO_FUNC_UART);

    dma_ch_rx = dma_claim_unused_channel(true);
    dma_channel_config c_rx = dma_channel_get_default_config(dma_ch_rx);
    // Single byte transfer
    channel_config_set_transfer_data_size(&c_rx, DMA_SIZE_8);
    // Always reading from static UART register
    channel_config_set_read_increment(&c_rx, false); 
    // Writing to increasing memory address    
    channel_config_set_write_increment(&c_rx, true); 
    // Tell the DMA what to be triggered by 
    channel_config_set_dreq(&c_rx, STREAMING_DREQ_RX);
    // 512 byte circular buffer. The "true" means that this applies
    // to the write address, which is what is relevant for receiving
    // data from the UART.
    channel_config_set_ring(&c_rx, true, UART_RX_BUF_BITS);
    channel_config_set_enable(&c_rx, true);

    dma_channel_configure(
        dma_ch_rx,
        &c_rx,
        // Destination address        
        rx_buf,
        // Source address (UART Data Register)
        &uart_get_hw(STREAMING_UART)->dr, 
        // Full size of receive buffer. Using RP2350 self-trigger to keep 
        // the transfer running continuously.
        dma_encode_transfer_count_with_self_trigger(UART_RX_BUF_SIZE),
        // Not enabled yet
        false);
    
    dma_ch_tx = dma_claim_unused_channel(true);
    dma_channel_config c_tx = dma_channel_get_default_config(dma_ch_tx);
    channel_config_set_transfer_data_size(&c_tx, DMA_SIZE_8);
    // Always write to static UART register
    channel_config_set_write_increment(&c_tx, false); 
    // Reading from increasing memory address    
    channel_config_set_read_increment(&c_tx, true); 
    // Tell the DMA what to be triggered by 
    channel_config_set_dreq(&c_tx, STREAMING_DREQ_TX);
    // Circular ring buffer. The "false" means that this applies
    // to the read address, which is what is relevant for sending
    // data to the UART.
    channel_config_set_ring(&c_tx, false, UART_TX_BUF_BITS);
    channel_config_set_enable(&c_tx, true);
    
    dma_channel_configure(
        dma_ch_tx,
        &c_tx,
        &uart_get_hw(STREAMING_UART)->dr,
        TxBuf,
        UART_TX_BUF_SIZE,
        // Not started yet
        false);

    // Start the ball rolling on the RX side
    dma_channel_start(dma_ch_rx);
    enabled = true;
}

/** 
 * @brief Puts outbound data into a circular transmit queue for later processing
 * by the DMA system.
 * 
 * @returns 0 If the entire message was accepted
 */
static int queueForTx(const uint8_t* data, unsigned len) {
    unsigned spaceAvailable = UART_TX_BUF_SIZE - TxBufLen;
    if (len > spaceAvailable)
        return -1;
    for (unsigned i = 0; i < len; i++) {
        TxBuf[TxBufWrPtr] = data[i];
        // NOTE: It's very important that the write pointer and the length
        // be updated in tandem.
        TxBufWrPtr = (TxBufWrPtr + 1) & UART_TX_BUF_MASK;
        TxBufLen++;
    }
    return 0;
}

// Should be called whenever data is queued and on every tick to keep pushing
// transmit data into the DMA system.
static void startTxDMAIfPossible() {

    bool dmaRunning = (dma_hw->ch[dma_ch_tx].transfer_count & UART_TX_BUF_MASK_COUNT) != 0;
    // Look to see if we just finished a DMA transfer
    if (TxDmaInProcess && !dmaRunning) {
        // Move our version of the read pointer forward to prepare for next time. 
        // This pointer should track the DMA read address.
        // NOTE: It's very important that the read pointer and the length
        // be updated in tandem.
        TxBufRdPtr = (TxBufRdPtr + TxDmaLength) & UART_TX_BUF_MASK;
        TxBufLen -= TxDmaLength;
        TxDmaInProcess = false;
        TxDmaLength = 0;
    }
    // Check to make sure there isn't already a TX in process. 
    if (dmaRunning) {
        OverlapSendDiscardedCount++;
        return;
    }
    // Anything pending?
    if (TxBufLen == 0)
        return;
    // Trigger the DMA. Keep in mind that we are configured in DMA ring mode
    // so the wrap around the end of the buffer will happen automatically.
    dma_channel_set_read_addr(dma_ch_tx, TxBuf + TxBufRdPtr, false);
    dma_channel_set_trans_count(dma_ch_tx, TxBufLen, false);
    dma_channel_start(dma_ch_tx);
    TxDmaInProcess = true;
    TxDmaLength = TxBufLen;
}

void networkAudioReceiveIfAvailable(payloadReceiveProcessor cb) {

    if (!enabled) 
        return;

    // Force cache consistency. 
    // 
    // Per datasheet: Inserts a DSB instruction in to the code path. The DSB operation 
    // completes when all explicit memory accesses before this instruction complete.
    __dsb();

    // Get the DMA live write pointer (will be moving continuously)
    // Here is what we'd like to do:
    //
    //    const uint8_t* dmaWritePtr = (const uint8_t* )dma_hw->ch[dma_ch_rx].write_addr;
    //
    // But NB: Please see: https://github.com/raspberrypi/pico-feedback/issues/208
    // There were some problems in the RP2040/RP2350. (RP2040-E12).  Basically, the 
    // WRITE_ADDR can get ahead of reality in the ring case (that we are using).
    //
    // So here is what we need to do to work around the defect. The top bits of the 
    // TRANS_COUNT have special meaning on the RP2350 so we only focus on the low end 
    // of the counter.
    unsigned transferCountRemaining = (dma_hw->ch[dma_ch_rx].transfer_count & UART_RX_BUF_MASK_COUNT);
    unsigned dmaWritePtr = UART_RX_BUF_SIZE - transferCountRemaining;
    // Wrap in the case where the DMA and gone all the way to the end
    if (dmaWritePtr == UART_RX_BUF_SIZE)
        dmaWritePtr = 0;

    // Process the received bytes if possible.
    rxBufHandler.processRxBuf(
        dmaWritePtr,
        // This callback is fired for each **complete** message pulled from the circular
        // buffer. The header byte/CRC are NOT included in the payload sent to the callback.
        [cb](const uint8_t* decodedBuf, unsigned decodedLen) {
            cb(decodedBuf, decodedLen);
            RxFrameCount++;
        }
    );
    // Check if there is anything waiting to go out
    startTxDMAIfPossible();
}

void networkAudioSend(const uint8_t* frame, unsigned len) { 
    if (enabled) {
        assert(len == PAYLOAD_SIZE);

        // Encode the message in COBS format and add a CRC
        uint8_t txFrame[NETWORK_MESSAGE_SIZE];
        DigitalAudioPortRxHandler::encodeMsg(frame, PAYLOAD_SIZE,
            txFrame, NETWORK_MESSAGE_SIZE);

        // Ship out
        queueForTx(txFrame, NETWORK_MESSAGE_SIZE);
        startTxDMAIfPossible();
    }
}

}
