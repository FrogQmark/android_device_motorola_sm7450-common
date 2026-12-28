/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above
 *       copyright notice, this list of conditions and the following
 *       disclaimer in the documentation and/or other materials provided
 *       with the distribution.
 *     * Neither the name of The Linux Foundation nor the names of its
 *       contributors may be used to endorse or promote products derived
 *       from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * Changes from Qualcomm Innovation Center are provided under the following license:
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include "effect.h"

#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))

#include "generated_effect.h"

static const struct effect_stream primitives[] = {
    {
        .effect_id = 0, // NOOP
        .length = 0,
        .play_rate_hz = 24000,
        .data = effect_0_0_strong,
    },
    {
        .effect_id = 1, // CLICK
        .length = ARRAY_SIZE(effect_1_8_strong),
        .play_rate_hz = 24000,
        .data = effect_1_8_strong,
    },
    {
        .effect_id = 2, // THUD
        .length = ARRAY_SIZE(effect_1_6_strong),
        .play_rate_hz = 24000,
        .data = effect_1_6_strong,
    },
    {
        .effect_id = 3, // SPIN
        .length = ARRAY_SIZE(effect_0_1_strong),
        .play_rate_hz = 24000,
        .data = effect_0_1_strong,
    },
    {
        .effect_id = 4, // QUICK_RISE
        .length = ARRAY_SIZE(effect_1_7_strong),
        .play_rate_hz = 24000,
        .data = effect_1_7_strong,
    },
    {
        .effect_id = 5, // SLOW_RISE
        .length = ARRAY_SIZE(effect_1_5_strong),
        .play_rate_hz = 24000,
        .data = effect_1_5_strong,
    },
    {
        .effect_id = 6, // QUICK_FALL
        .length = ARRAY_SIZE(effect_0_0_strong),
        .play_rate_hz = 24000,
        .data = effect_0_0_strong,
    },
    {
        .effect_id = 7, // LIGHT_TICK
        .length = ARRAY_SIZE(effect_0_0_strong),
        .play_rate_hz = 24000,
        .data = effect_0_0_strong,
    },
    {
        .effect_id = 8, // LOW_TICK
        .length = ARRAY_SIZE(effect_0_2_strong),
        .play_rate_hz = 24000,
        .data = effect_0_2_strong,
    },
};

const struct effect_stream *get_effect_stream(uint32_t effect_id)
{
    int i;

    if ((effect_id & 0x8000) != 0) {
        effect_id = effect_id & 0x7fff;

        for (i = 0; i < ARRAY_SIZE(primitives); i++) {
            if (effect_id == primitives[i].effect_id)
                return &primitives[i];
        }
    } else {
        for (i = 0; i < ARRAY_SIZE(effects); i++) {
            if (effect_id == effects[i].effect_id)
                return &effects[i];
        }
    }

    return NULL;
}
