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
#include <cstring>
#include <cassert>
#include <iostream>

#include "NetworkAudioFrame.h"

namespace kc1fsz {

bool NetworkAudioFrame::isSilent() const {
    for (unsigned i = 0; i < audioLen; i++)
        if (audio[i] != 0) 
            return false;
    return true;
}

bool NetworkAudioFrame::operator==(const NetworkAudioFrame& other) const {
    return memcmp(audio, other.audio, sizeof(NetworkAudioFrame)) == 0 &&
        seq == other.seq;
}

void NetworkAudioFrame::loadFromRaw(const void* raw, unsigned rawSize) {
    assert(sizeof(NetworkAudioFrame) == rawSize);
    memcpy(this, raw, sizeof(NetworkAudioFrame));
}

}
