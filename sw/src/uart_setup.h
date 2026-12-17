#pragma once

#include <cstdint>

namespace kc1fsz {

void streaming_uart_setup();

/**
 * The callback used to deliver a complete inbound audio frame from the network.
 */
typedef void (*payloadReceiveProcessor)(const uint8_t* payload, unsigned payloadLen);

/**
 * Called on every audio tick. Checks for inbound network audio and 
 * dispatches the callback if any is available.
 */
void networkAudioReceiveIfAvailable(payloadReceiveProcessor cb);

/**
 * Encodes the audio frame appropriately and does the actual transmit.
 *
 * @param audioFrame Does not include header/CRC/COBS
 * @param len 
 */
void networkAudioSend(const uint8_t* audioFrame, unsigned len);

}

