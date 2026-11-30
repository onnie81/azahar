// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <algorithm>
#include <cstddef>
#include "audio_core/hle/mixers.h"
#include "common/assert.h"
#include "common/logging/log.h"

namespace AudioCore::HLE {

void Mixers::Reset() {
    current_frame.fill({});
    state = {};
}

void Mixers::Sleep() {
    backup_state = state;
    backup_frame = current_frame;
}

void Mixers::Wakeup() {
    state = backup_state;
    current_frame = backup_frame;
    backup_state = {};
    backup_frame.fill({});
}

DspStatus Mixers::Tick(DspConfiguration& config, const IntermediateMixSamples& read_samples,
                       IntermediateMixSamples& write_samples,
                       const std::array<QuadFrame32, 3>& input) {
    ParseConfig(config);

    AuxReturn(read_samples);
    AuxSend(write_samples, input);

    ApplyEffects();

    MixCurrentFrame();

    return GetCurrentStatus();
}

void Mixers::TakeOver(const DspConfiguration& configuration) {
    using D = DspConfiguration;
    Reset();
    D config = configuration;
    config.dirty_raw =
        decltype(D::master_volume_dirty)::mask | decltype(D::aux_return_volume_0_dirty)::mask |
        decltype(D::aux_return_volume_1_dirty)::mask | decltype(D::output_format_dirty)::mask |
        decltype(D::aux_bus_enable_0_dirty)::mask | decltype(D::aux_bus_enable_1_dirty)::mask |
        decltype(D::delay_effect_0_dirty)::mask | decltype(D::delay_effect_1_dirty)::mask;
    for (auto& delay : config.delay_effect) {
        delay.dirty_raw = decltype(D::DelayEffect::enable_dirty)::mask |
                          decltype(D::DelayEffect::work_buffer_address_dirty)::mask |
                          decltype(D::DelayEffect::other_dirty)::mask;
    }
    ParseConfig(config);
}

void Mixers::ParseConfig(DspConfiguration& config) {
    if (!config.dirty_raw) {
        return;
    }

    if (config.aux_bus_enable_0_dirty) {
        config.aux_bus_enable_0_dirty.Assign(0);
        state.aux_bus_enable[0] = config.aux_bus_enable[0] != 0;
        LOG_TRACE(Audio_DSP, "mixers aux_bus_enable[0] = {}", config.aux_bus_enable[0]);
    }

    if (config.aux_bus_enable_1_dirty) {
        config.aux_bus_enable_1_dirty.Assign(0);
        state.aux_bus_enable[1] = config.aux_bus_enable[1] != 0;
        LOG_TRACE(Audio_DSP, "mixers aux_bus_enable[1] = {}", config.aux_bus_enable[1]);
    }

    if (config.master_volume_dirty) {
        config.master_volume_dirty.Assign(0);
        state.intermediate_mixer_volume[0] = config.master_volume;
        LOG_TRACE(Audio_DSP, "mixers master_volume = {}", config.master_volume);
    }

    if (config.aux_return_volume_0_dirty) {
        config.aux_return_volume_0_dirty.Assign(0);
        state.intermediate_mixer_volume[1] = config.aux_return_volume[0];
        LOG_TRACE(Audio_DSP, "mixers aux_return_volume[0] = {}", config.aux_return_volume[0]);
    }

    if (config.aux_return_volume_1_dirty) {
        config.aux_return_volume_1_dirty.Assign(0);
        state.intermediate_mixer_volume[2] = config.aux_return_volume[1];
        LOG_TRACE(Audio_DSP, "mixers aux_return_volume[1] = {}", config.aux_return_volume[1]);
    }

    if (config.output_format_dirty) {
        config.output_format_dirty.Assign(0);
        state.output_format = config.output_format;
        LOG_TRACE(Audio_DSP, "mixers output_format = {}",
                  static_cast<std::size_t>(config.output_format));
    }

    if (config.delay_effect_0_dirty) {
        config.delay_effect_0_dirty.Assign(0);
        state.delay_effect[0].ParseConfig(config.delay_effect[0], 0);
    }

    if (config.delay_effect_1_dirty) {
        config.delay_effect_1_dirty.Assign(0);
        state.delay_effect[1].ParseConfig(config.delay_effect[1], 1);
    }

    if (config.reverb_effect_0_dirty) {
        config.reverb_effect_0_dirty.Assign(0);
        state.reverb_effect[0].ParseConfig(config.reverb_effect[0], 0);
    }

    if (config.reverb_effect_1_dirty) {
        config.reverb_effect_1_dirty.Assign(0);
        state.reverb_effect[1].ParseConfig(config.reverb_effect[1], 1);
    }

    if (config.headphones_connected_dirty) {
        config.headphones_connected_dirty.Assign(0);
        // Do nothing. (Note: Whether headphones are connected does affect coefficients used for
        // surround sound.)
        LOG_TRACE(Audio_DSP, "mixers headphones_connected={}", config.headphones_connected);
    }

    if (config.dirty_raw) {
        LOG_DEBUG(Audio_DSP, "mixers remaining_dirty={:x}", config.dirty_raw);
    }

    config.dirty_raw = 0;
}

static s16 ClampToS16(s32 value) {
    return static_cast<s16>(std::clamp(value, -32768, 32767));
}

static std::array<s16, 2> AddAndClampToS16(const std::array<s16, 2>& a,
                                           const std::array<s16, 2>& b) {
    return {ClampToS16(static_cast<s32>(a[0]) + static_cast<s32>(b[0])),
            ClampToS16(static_cast<s32>(a[1]) + static_cast<s32>(b[1]))};
}

void Mixers::DownmixAndMixIntoCurrentFrame(float gain, const QuadFrame32& samples) {
    // TODO(merry): Limiter. (Currently we're performing final mixing assuming a disabled limiter.)

    switch (state.output_format) {
    case OutputFormat::Mono:
        std::transform(
            current_frame.begin(), current_frame.end(), samples.begin(), current_frame.begin(),
            [gain](const std::array<s16, 2>& accumulator,
                   const std::array<s32, 4>& sample) -> std::array<s16, 2> {
                // Downmix to mono
                s16 mono = ClampToS16(static_cast<s32>(
                    (gain * sample[0] + gain * sample[1] + gain * sample[2] + gain * sample[3]) /
                    2));
                // Mix into current frame
                return AddAndClampToS16(accumulator, {mono, mono});
            });
        return;

    case OutputFormat::Surround:
        // TODO(merry): Implement surround sound.
        // fallthrough

    case OutputFormat::Stereo:
        std::transform(
            current_frame.begin(), current_frame.end(), samples.begin(), current_frame.begin(),
            [gain](const std::array<s16, 2>& accumulator,
                   const std::array<s32, 4>& sample) -> std::array<s16, 2> {
                // Downmix to stereo
                s16 left = ClampToS16(static_cast<s32>(gain * sample[0] + gain * sample[2]));
                s16 right = ClampToS16(static_cast<s32>(gain * sample[1] + gain * sample[3]));
                // Mix into current frame
                return AddAndClampToS16(accumulator, {left, right});
            });
        return;
    }

    UNREACHABLE_MSG("Invalid output_format {}", static_cast<std::size_t>(state.output_format));
}

void Mixers::AuxReturn(const IntermediateMixSamples& read_samples) {
    // NOTE: read_samples.mix{1,2}.pcm32 annoyingly have their dimensions in reverse order to
    // QuadFrame32.

    if (state.aux_bus_enable[0]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                state.intermediate_mix_buffer[1][sample][channel] =
                    read_samples.mix1.pcm32[channel][sample];
            }
        }
    }

    if (state.aux_bus_enable[1]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                state.intermediate_mix_buffer[2][sample][channel] =
                    read_samples.mix2.pcm32[channel][sample];
            }
        }
    }
}

void Mixers::AuxSend(IntermediateMixSamples& write_samples,
                     const std::array<QuadFrame32, 3>& input) {
    // NOTE: read_samples.mix{1,2}.pcm32 annoyingly have their dimensions in reverse order to
    // QuadFrame32.

    state.intermediate_mix_buffer[0] = input[0];

    if (state.aux_bus_enable[0]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                write_samples.mix1.pcm32[channel][sample] = input[1][sample][channel];
            }
        }
    } else {
        state.intermediate_mix_buffer[1] = input[1];
    }

    if (state.aux_bus_enable[1]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                write_samples.mix2.pcm32[channel][sample] = input[2][sample][channel];
            }
        }
    } else {
        state.intermediate_mix_buffer[2] = input[2];
    }
}

void Mixers::ApplyEffects() {
    for (u32 i = 0; i < 2; i++) {
        state.delay_effect[i].ProcessFrame(state.intermediate_mix_buffer[i + 1]);
        state.reverb_effect[i].ProcessFrame(state.intermediate_mix_buffer[i + 1]);
    }
}

void Mixers::MixCurrentFrame() {
    current_frame.fill({});

    // TODO(SachinV): This is probably not accurate, based on symbols from FE:Fates,
    // state.intermediate_mixer_volume[0] represents the master volume
    for (std::size_t mix = 0; mix < 3; mix++) {
        DownmixAndMixIntoCurrentFrame(state.intermediate_mixer_volume[mix],
                                      state.intermediate_mix_buffer[mix]);
    }

    // TODO(merry): Compressor. (We currently assume a disabled compressor.)
}

DspStatus Mixers::GetCurrentStatus() const {
    DspStatus status;
    status.unknown = 0;
    status.dropped_frames = 0;
    return status;
}

void Mixers::WriteConfig(DspConfiguration& config, const DspConfiguration& other) const {
    // What the mixers do not keep the application usually sets once, in one region: the value of
    // the other region is taken where this one has none.
    const auto keep = [&config, &other](auto& field, const auto& other_field, u32 dirty) {
        if ((config.dirty_raw & dirty) == 0) {
            if (field == 0) {
                field = other_field;
            }
            config.dirty_raw = config.dirty_raw | dirty;
        }
    };
    keep(config.output_buffer_count, other.output_buffer_count,
         decltype(config.output_buffer_count_dirty)::mask);
    keep(config.clipping_mode, other.clipping_mode, decltype(config.clipping_mode_dirty)::mask);
    keep(config.headphones_connected, other.headphones_connected,
         decltype(config.headphones_connected_dirty)::mask);
    keep(config.surround_depth, other.surround_depth, decltype(config.surround_depth_dirty)::mask);
    keep(config.surround_speaker_position, other.surround_speaker_position,
         decltype(config.surround_speaker_position_dirty)::mask);
    keep(config.rear_ratio, other.rear_ratio, decltype(config.rear_ratio_dirty)::mask);
    keep(config.aux_front_bypass[0], other.aux_front_bypass[0],
         decltype(config.aux_front_bypass_0_dirty)::mask);
    keep(config.aux_front_bypass[1], other.aux_front_bypass[1],
         decltype(config.aux_front_bypass_1_dirty)::mask);
    if (!config.sync_mode_dirty) {
        if (config.sync_mode == 0) {
            config.sync_mode = other.sync_mode;
        }
        config.sync_mode_dirty.Assign(1);
    }

    // What the application changed and was not taken yet stays.
    if (!config.master_volume_dirty) {
        config.master_volume = state.intermediate_mixer_volume[0];
        config.master_volume_dirty.Assign(1);
    }
    if (!config.aux_return_volume_0_dirty) {
        config.aux_return_volume[0] = state.intermediate_mixer_volume[1];
        config.aux_return_volume_0_dirty.Assign(1);
    }
    if (!config.aux_return_volume_1_dirty) {
        config.aux_return_volume[1] = state.intermediate_mixer_volume[2];
        config.aux_return_volume_1_dirty.Assign(1);
    }
    if (!config.output_format_dirty) {
        config.output_format = state.output_format;
        config.output_format_dirty.Assign(1);
    }
    for (std::size_t i = 0; i < 2; ++i) {
        const u32 bus_dirty = 1u << (config.aux_bus_enable_0_dirty.position + i);
        if ((config.dirty_raw & bus_dirty) == 0) {
            config.aux_bus_enable[i] = state.aux_bus_enable[i] ? 1 : 0;
            config.dirty_raw = config.dirty_raw | bus_dirty;
        }
        const u32 delay_dirty = 1u << (config.delay_effect_0_dirty.position + i);
        auto& delay = config.delay_effect[i];
        if ((config.dirty_raw & delay_dirty) == 0) {
            state.delay_effect[i].WriteConfig(delay);
            if (delay.enable && delay.work_buffer_address == 0) {
                delay.work_buffer_address = other.delay_effect[i].work_buffer_address;
                delay.outputs = other.delay_effect[i].outputs;
            }
            config.dirty_raw = config.dirty_raw | delay_dirty;
        }
    }
}

} // namespace AudioCore::HLE
