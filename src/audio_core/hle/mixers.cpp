// Copyright 2016-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <memory>
#include "audio_core/hle/common.h"
#include "audio_core/hle/legacy_state.h"
#include "audio_core/hle/mixers.h"
#include "common/logging/log.h"

namespace AudioCore::HLE {

namespace {

u16 VolumeToFixed(float volume) {
    return static_cast<u16>(std::min<u32>(FloatToFixed(volume, 15), 0x7FFF));
}

void ScaleFrame(QuadFrame32& frame, u16 volume) {
    for (auto& sample : frame) {
        for (auto& value : sample) {
            value = MulQ15Low32(value, volume);
        }
    }
}

// The soft clip is the cubic y = 1.5u - 0.5u^3 of u = 2x/3 in Q15, so a mix up to 1.5
// times full scale is compressed rather than clipped.
s16 SoftClip(s64 sample) {
    const s64 u = Saturate16(MulQ15(sample, 0x5555));
    const s64 a = MulQ15(u, 0x6000);
    const s64 square = MulQ15(a, a);
    const s64 b = MulQ15(square, -9708);
    return Saturate16(((b + 0x4000) * a) >> 13);
}

} // Anonymous namespace

void Mixers::Reset() {
    current_frame.fill({});
    state = {};
    state.surround.Reset(surround_filters);
}

void Mixers::SaveSleepState(DspSleepState& sleep_state) const {
    auto& config = sleep_state.config;
    config = {};
    config.master_volume.value = state.master_volume;
    for (std::size_t i = 0; i < 2; i++) {
        config.aux_return_volume[i].value = state.aux_return_volume[i];
        config.aux_front_bypass[i] = state.aux_front_bypass[i];
        config.aux_bus_enable[i] = state.aux_bus_enable[i];
    }
    config.output_format = state.output_format;
    config.clipping_mode = state.soft_clip;
    config.headphones_connected = state.headphones_connected;
    config.surround_depth = state.surround.GetDepth();
    config.surround_iir_enable = state.surround.GetIirEnable();
    config.rear_ratio = static_cast<u16>(state.rear_ratio);
}

void Mixers::RestoreSleepState(const DspSleepState& sleep_state) {
    // On hardware, the effects, the frames being output and the surround settings other than the
    // headphones keep running across a sleep. A wakeup sets the output format to stereo and
    // switches the surround to speakers, which clears its filter history.
    state.output_format = OutputFormat::Stereo;
    state.headphones_connected = 0;
    state.surround.SetHeadphones(false);
    ApplySleepConfig(sleep_state.config);
}

void Mixers::ApplySleepConfig(const DspSleepConfig& config) {
    state.master_volume = config.master_volume.value;
    for (std::size_t i = 0; i < 2; i++) {
        state.aux_return_volume[i] = config.aux_return_volume[i].value;
        state.aux_front_bypass[i] = config.aux_front_bypass[i] != 0;
        state.aux_bus_enable[i] = config.aux_bus_enable[i] != 0;
    }
    state.soft_clip = config.clipping_mode != 0;
    const u16 rear_ratio = config.rear_ratio;
    state.rear_ratio = rear_ratio == 0x8000 ? 0x8000 : static_cast<s16>(rear_ratio);
}

DspStatus Mixers::Tick(SharedMemory& region, IntermediateMixSamples& aux_samples,
                       const IntermediateMixes& input) {
    state.intermediate_mix_buffer[0] = input.mix[0];
    ProcessAuxBus(0, aux_samples.mix1, input.mix[1]);
    ProcessAuxBus(1, aux_samples.mix2, input.mix[2]);

    MixCurrentFrame(input);

    // The new configuration applies from the next frame, as the DSP firmware does
    ParseConfig(region);

    return GetCurrentStatus();
}

void Mixers::TakeOver(const DspSleepState& sleep_state, const DspConfiguration& configuration,
                      const SharedMemory& region) {
    using D = DspConfiguration;
    Reset();
    ApplySleepConfig(sleep_state.config);
    const auto& config = sleep_state.config;
    state.output_format = config.output_format;
    state.headphones_connected = config.headphones_connected;
    state.surround.SetHeadphones(config.headphones_connected == 1);
    state.surround.SetDepth(config.surround_depth);
    state.surround.SetIirEnable(config.surround_iir_enable != 0);

    // The effects are not in the state block, and the surround tables are the ones the application
    // wrote or had the firmware write back.
    auto memory = std::make_unique<SharedMemory>(region);
    D& settings = memory->dsp_configuration;
    settings = configuration;
    settings.dirty_raw =
        decltype(D::delay_effect_0_dirty)::mask | decltype(D::delay_effect_1_dirty)::mask |
        decltype(D::reverb_effect_0_dirty)::mask | decltype(D::reverb_effect_1_dirty)::mask;
    for (auto& delay : settings.delay_effect) {
        delay.dirty_raw = 0x7;
    }
    for (auto& reverb : settings.reverb_effect) {
        reverb.dirty_raw = 0x7;
    }
    const auto written = [](const auto& table) {
        const auto* bytes = reinterpret_cast<const u8*>(&table);
        return std::any_of(bytes, bytes + sizeof(table), [](u8 b) { return b != 0; });
    };
    const auto table = [&](const auto& t, u32 dirty) {
        if (written(t)) {
            settings.dirty_raw = settings.dirty_raw | dirty;
        }
    };
    table(memory->surround_special_filter, decltype(D::surround_special_filter_dirty)::mask);
    table(memory->surround_speaker_fir, decltype(D::surround_speaker_fir_dirty)::mask);
    table(memory->surround_headphone_fir, decltype(D::surround_headphone_fir_dirty)::mask);
    table(memory->surround_speaker_iir, decltype(D::surround_speaker_iir_dirty)::mask);
    table(memory->surround_headphone_iir, decltype(D::surround_headphone_iir_dirty)::mask);
    ParseConfig(*memory);
}

void Mixers::ParseConfig(SharedMemory& region) {
    DspConfiguration& config = region.dsp_configuration;
    if (!config.dirty_raw) {
        return;
    }

    if (config.aux_front_bypass_0_dirty) {
        config.aux_front_bypass_0_dirty.Assign(0);
        state.aux_front_bypass[0] = config.aux_front_bypass[0] != 0;
        LOG_TRACE(Audio_DSP, "mixers aux_front_bypass[0] = {}", config.aux_front_bypass[0]);
    }

    if (config.aux_front_bypass_1_dirty) {
        config.aux_front_bypass_1_dirty.Assign(0);
        state.aux_front_bypass[1] = config.aux_front_bypass[1] != 0;
        LOG_TRACE(Audio_DSP, "mixers aux_front_bypass[1] = {}", config.aux_front_bypass[1]);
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
        state.master_volume = VolumeToFixed(config.master_volume);
        LOG_TRACE(Audio_DSP, "mixers master_volume = {}", config.master_volume);
    }

    if (config.aux_return_volume_0_dirty) {
        config.aux_return_volume_0_dirty.Assign(0);
        state.aux_return_volume[0] = VolumeToFixed(config.aux_return_volume[0]);
        LOG_TRACE(Audio_DSP, "mixers aux_return_volume[0] = {}", config.aux_return_volume[0]);
    }

    if (config.aux_return_volume_1_dirty) {
        config.aux_return_volume_1_dirty.Assign(0);
        state.aux_return_volume[1] = VolumeToFixed(config.aux_return_volume[1]);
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

    if (config.rear_ratio_dirty) {
        config.rear_ratio_dirty.Assign(0);
        const u16 rear_ratio = config.rear_ratio;
        // On hardware, a rear ratio of 0x8000 adds the rear channels at +1.0, not -1.0.
        state.rear_ratio = rear_ratio == 0x8000 ? 0x8000 : static_cast<s16>(rear_ratio);
        LOG_TRACE(Audio_DSP, "mixers rear_ratio = {}", rear_ratio);
    }

    if (config.clipping_mode_dirty) {
        config.clipping_mode_dirty.Assign(0);
        state.soft_clip = config.clipping_mode != 0;
        LOG_TRACE(Audio_DSP, "mixers clipping_mode = {}", config.clipping_mode);
    }

    ParseSurroundConfig(region);

    if (config.dirty_raw) {
        LOG_DEBUG(Audio_DSP, "mixers remaining_dirty={:x}", config.dirty_raw);
    }

    config.dirty_raw = 0;
}

void Mixers::ParseSurroundConfig(SharedMemory& region) {
    DspConfiguration& config = region.dsp_configuration;
    Surround& surround = state.surround;

    if (config.headphones_connected_dirty) {
        config.headphones_connected_dirty.Assign(0);
        if (config.headphones_connected != state.headphones_connected) {
            state.headphones_connected = config.headphones_connected;
            surround.SetHeadphones(config.headphones_connected == 1);
        }
        LOG_TRACE(Audio_DSP, "mixers headphones_connected={}", config.headphones_connected);
    }

    if (config.surround_depth_dirty) {
        config.surround_depth_dirty.Assign(0);
        surround.SetDepth(config.surround_depth);
        LOG_TRACE(Audio_DSP, "mixers surround_depth={}", config.surround_depth);
    }

    if (config.surround_special_filter_dirty) {
        config.surround_special_filter_dirty.Assign(0);
        surround.SetSpecialFilter(region.surround_special_filter);
    }

    if (config.surround_speaker_fir_dirty) {
        config.surround_speaker_fir_dirty.Assign(0);
        surround.SetSpeakerFir(region.surround_speaker_fir);
    }

    if (config.surround_headphone_fir_dirty) {
        config.surround_headphone_fir_dirty.Assign(0);
        surround.SetHeadphoneFir(region.surround_headphone_fir);
    }

    if (config.surround_speaker_iir_dirty) {
        config.surround_speaker_iir_dirty.Assign(0);
        surround.SetSpeakerIir(region.surround_speaker_iir);
    }

    if (config.surround_headphone_iir_dirty) {
        config.surround_headphone_iir_dirty.Assign(0);
        surround.SetHeadphoneIir(region.surround_headphone_iir);
    }

    if (config.surround_iir_enable_dirty) {
        config.surround_iir_enable_dirty.Assign(0);
        surround.SetIirEnable(config.surround_iir_enable != 0);
        LOG_TRACE(Audio_DSP, "mixers surround_iir_enable={}", config.surround_iir_enable);
    }

    if (config.surround_speaker_position_dirty) {
        config.surround_speaker_position_dirty.Assign(0);
        // The firmware writes back its tables for the position to the application structures.
        surround.LoadSpeakerPosition(config.surround_speaker_position, region.surround_speaker_fir,
                                     region.surround_headphone_fir);
        LOG_TRACE(Audio_DSP, "mixers surround_speaker_position={}",
                  config.surround_speaker_position);
    }
}

void Mixers::ProcessAuxBus(std::size_t bus, IntermediateMixSamples::Samples& aux_samples,
                           const QuadFrame32& input) {
    // NOTE: aux_samples.pcm32 annoyingly has its dimensions in reverse order to QuadFrame32.
    QuadFrame32& buffer = state.intermediate_mix_buffer[bus + 1];

    // The firmware reads the aux return from the bank it writes the aux send, before writing
    // the send, so the ARM11 returns the send of two frames before. A bus that is off but has an
    // effect enabled works the same with its own mix in place of the return.
    if (state.aux_bus_enable[bus]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                buffer[sample][channel] = aux_samples.pcm32[channel][sample];
                aux_samples.pcm32[channel][sample] = input[sample][channel];
            }
        }
    } else if (IsBusActive(bus)) {
        buffer = input;
    } else {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                aux_samples.pcm32[channel][sample] = input[sample][channel];
            }
        }
        return;
    }

    // A return volume of 0 mutes the bus without scaling it.
    state.delay_effect[bus].ProcessFrame(buffer);
    state.reverb_effect[bus].ProcessFrame(buffer);
    if (state.aux_return_volume[bus] != 0) {
        ScaleFrame(buffer, state.aux_return_volume[bus]);
    }

    // On hardware, a bus that is off sends its mix after its effects and return volume.
    if (!state.aux_bus_enable[bus]) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 4; channel++) {
                aux_samples.pcm32[channel][sample] = buffer[sample][channel];
            }
        }
    }
}

bool Mixers::IsBusActive(std::size_t bus) const {
    return state.aux_bus_enable[bus] || state.delay_effect[bus].IsEnabled() ||
           state.reverb_effect[bus].IsEnabled();
}

void Mixers::MixCurrentFrame(const IntermediateMixes& input) {
    // The firmware sums the mixes in 32 bits. When an aux bus has aux_front_bypass set, its front
    // channels go to a separate pair that skips the surround processing and is added to the output
    // afterwards. In stereo and mono the bypass is added to the front channels, the rear channels
    // are added to the front ones scaled by the rear ratio, and the master volume scales every mix.
    // An aux bus reaches the output only when it is on or has an effect enabled.
    // TODO(merry): Compressor. (We currently assume a disabled compressor.)
    const auto& buffers = state.intermediate_mix_buffer;
    QuadFrame32 quad = buffers[0];
    StereoFrame32 bypass = input.front_bypass;
    const auto add = [](s32& sum, s32 value) {
        sum = static_cast<s32>(static_cast<u32>(sum) + static_cast<u32>(value));
    };
    for (std::size_t bus = 0; bus < 2; bus++) {
        if (!IsBusActive(bus) || state.aux_return_volume[bus] == 0) {
            continue;
        }
        const QuadFrame32& buffer = buffers[bus + 1];
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 2; channel++) {
                add(state.aux_front_bypass[bus] ? bypass[sample][channel] : quad[sample][channel],
                    buffer[sample][channel]);
            }
            for (std::size_t channel = 2; channel < 4; channel++) {
                add(quad[sample][channel], buffer[sample][channel]);
            }
        }
    }

    StereoFrame32 mix;
    if (state.output_format != OutputFormat::Mono && state.output_format != OutputFormat::Stereo) {
        state.surround.Process(quad, input.surround_front, mix);
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 2; channel++) {
                add(mix[sample][channel], bypass[sample][channel]);
            }
        }
    } else {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 2; channel++) {
                const s32 rear = MulQ15Low32(quad[sample][channel + 2], state.rear_ratio);
                mix[sample][channel] = quad[sample][channel];
                add(mix[sample][channel], bypass[sample][channel]);
                add(mix[sample][channel], rear);
            }
        }
        if (state.output_format == OutputFormat::Mono) {
            for (auto& sample : mix) {
                add(sample[0], sample[1]);
                sample[0] >>= 1;
                sample[1] = sample[0];
            }
        }
    }

    if (state.soft_clip) {
        for (std::size_t sample = 0; sample < samples_per_frame; sample++) {
            for (std::size_t channel = 0; channel < 2; channel++) {
                current_frame[sample][channel] =
                    SoftClip(MulQ15(mix[sample][channel], state.master_volume));
            }
        }
        return;
    }
    // On hardware, the scaled sample wraps to 24 bits before it is saturated.
    const s32* in = mix[0].data();
    s16* out = current_frame[0].data();
    const s32 volume = state.master_volume;
    for (std::size_t i = 0; i < 2 * samples_per_frame; i++) {
        out[i] = static_cast<s16>(std::clamp(Wrap24(MulQ15Low32(in[i], volume)), -32768, 32767));
    }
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
    keep(config.surround_speaker_position, other.surround_speaker_position,
         decltype(config.surround_speaker_position_dirty)::mask);
    if (!config.sync_mode_dirty) {
        if (config.sync_mode == 0) {
            config.sync_mode = other.sync_mode;
        }
        config.sync_mode_dirty.Assign(1);
    }

    // What the application changed and was not taken yet stays.
    const auto write = [&config](auto& field, auto value, u32 dirty) {
        if ((config.dirty_raw & dirty) == 0) {
            field = value;
            config.dirty_raw = config.dirty_raw | dirty;
        }
    };
    using D = DspConfiguration;
    write(config.master_volume, static_cast<float>(state.master_volume) / 32768.0f,
          decltype(D::master_volume_dirty)::mask);
    write(config.aux_return_volume[0], static_cast<float>(state.aux_return_volume[0]) / 32768.0f,
          decltype(D::aux_return_volume_0_dirty)::mask);
    write(config.aux_return_volume[1], static_cast<float>(state.aux_return_volume[1]) / 32768.0f,
          decltype(D::aux_return_volume_1_dirty)::mask);
    write(config.output_format, state.output_format, decltype(D::output_format_dirty)::mask);
    write(config.clipping_mode, static_cast<u16>(state.soft_clip ? 1 : 0),
          decltype(D::clipping_mode_dirty)::mask);
    write(config.rear_ratio, static_cast<u16>(state.rear_ratio), decltype(D::rear_ratio_dirty)::mask);
    write(config.headphones_connected, state.headphones_connected,
          decltype(D::headphones_connected_dirty)::mask);
    write(config.surround_depth, state.surround.GetDepth(), decltype(D::surround_depth_dirty)::mask);
    for (std::size_t i = 0; i < 2; ++i) {
        write(config.aux_front_bypass[i], static_cast<u16>(state.aux_front_bypass[i] ? 1 : 0),
              1u << (config.aux_front_bypass_0_dirty.position + i));
        write(config.aux_bus_enable[i], static_cast<u16>(state.aux_bus_enable[i] ? 1 : 0),
              1u << (config.aux_bus_enable_0_dirty.position + i));

        // The work buffers the effects use are the application's, from either region.
        const u32 delay_dirty = 1u << (config.delay_effect_0_dirty.position + i);
        if ((config.dirty_raw & delay_dirty) == 0) {
            auto& delay = config.delay_effect[i];
            state.delay_effect[i].WriteConfig(delay);
            if (delay.enable && delay.work_buffer_address == 0) {
                delay.work_buffer_address = other.delay_effect[i].work_buffer_address;
            }
            config.dirty_raw = config.dirty_raw | delay_dirty;
        }
        const u32 reverb_dirty = 1u << (config.reverb_effect_0_dirty.position + i);
        if ((config.dirty_raw & reverb_dirty) == 0) {
            auto& reverb = config.reverb_effect[i];
            state.reverb_effect[i].WriteConfig(reverb);
            if (reverb.enable && reverb.pre_delay_buffer_address == 0) {
                const auto& o = other.reverb_effect[i];
                reverb.early_delay_buffer_address = o.early_delay_buffer_address;
                reverb.pre_delay_buffer_address = o.pre_delay_buffer_address;
                reverb.comb_buffer_address[0] = o.comb_buffer_address[0];
                reverb.comb_buffer_address[1] = o.comb_buffer_address[1];
                reverb.all_pass_buffer_address = o.all_pass_buffer_address;
            }
            config.dirty_raw = config.dirty_raw | reverb_dirty;
        }
    }
}

void Mixers::LoadLegacyState(const Legacy::Mixers& legacy) {
    Reset();
    const Legacy::MixerState& old = legacy.state;
    current_frame = legacy.current_frame;

    state.master_volume = VolumeToFixed(old.intermediate_mixer_volume[0]);
    state.aux_return_volume = {VolumeToFixed(old.intermediate_mixer_volume[1]),
                               VolumeToFixed(old.intermediate_mixer_volume[2])};
    state.aux_bus_enable = old.aux_bus_enable;
    state.output_format = old.output_format;

    // The delay effect kept the configuration it was given, on all four channels.
    const auto q7 = [](float value) { return static_cast<s16>(std::lround(value * 128.0f)); };
    for (std::size_t i = 0; i < old.delay_effect.size(); i++) {
        const Legacy::DelayEffect& delay = old.delay_effect[i];
        if (!delay.enabled) {
            continue;
        }
        DspConfiguration::DelayEffect config{};
        config.enable_dirty.Assign(1);
        config.other_dirty.Assign(1);
        config.enable = 1;
        config.outputs = 4;
        config.frame_count = static_cast<u16>(delay.delay_samples / samples_per_frame);
        config.g = q7(delay.g);
        config.a = q7(delay.a);
        config.b = q7(delay.b);
        state.delay_effect[i].ParseConfig(config, i);
    }
}

void Mixers::FinishLegacyLoad(const SharedMemory& newer, const SharedMemory& older) {
    // The application writes a setting once, in the region of that frame, so each comes from the
    // region that has it.
    using D = DspConfiguration;
    auto memory = std::make_unique<SharedMemory>(newer);
    D& config = memory->dsp_configuration;
    const D& other = older.dsp_configuration;
    config.dirty_raw = 0;
    const auto take = [&config](auto& field, const auto& other_field, u32 dirty) {
        if (field == 0) {
            field = other_field;
        }
        if (field != 0) {
            config.dirty_raw = config.dirty_raw | dirty;
        }
    };
    take(config.rear_ratio, other.rear_ratio, decltype(D::rear_ratio_dirty)::mask);
    take(config.clipping_mode, other.clipping_mode, decltype(D::clipping_mode_dirty)::mask);
    take(config.headphones_connected, other.headphones_connected,
         decltype(D::headphones_connected_dirty)::mask);
    take(config.surround_depth, other.surround_depth, decltype(D::surround_depth_dirty)::mask);
    take(config.surround_iir_enable, other.surround_iir_enable,
         decltype(D::surround_iir_enable_dirty)::mask);
    take(config.surround_speaker_position, other.surround_speaker_position,
         decltype(D::surround_speaker_position_dirty)::mask);
    take(config.aux_front_bypass[0], other.aux_front_bypass[0],
         decltype(D::aux_front_bypass_0_dirty)::mask);
    take(config.aux_front_bypass[1], other.aux_front_bypass[1],
         decltype(D::aux_front_bypass_1_dirty)::mask);
    for (std::size_t i = 0; i < std::size(config.reverb_effect); i++) {
        auto& reverb = config.reverb_effect[i];
        if (reverb.enable == 0) {
            reverb = other.reverb_effect[i];
        }
        if (reverb.enable != 0) {
            reverb.dirty_raw = 0x7;
            config.dirty_raw = config.dirty_raw | (1u << (config.reverb_effect_0_dirty.position + i));
        }
    }
    const auto table = [&config](auto& field, const auto& other_field, u32 dirty) {
        const auto written = [](const auto& t) {
            const auto* bytes = reinterpret_cast<const u8*>(&t);
            return std::any_of(bytes, bytes + sizeof(t), [](u8 value) { return value != 0; });
        };
        if (!written(field)) {
            field = other_field;
        }
        if (written(field)) {
            config.dirty_raw = config.dirty_raw | dirty;
        }
    };
    table(memory->surround_special_filter, older.surround_special_filter,
          decltype(D::surround_special_filter_dirty)::mask);
    table(memory->surround_speaker_fir, older.surround_speaker_fir,
          decltype(D::surround_speaker_fir_dirty)::mask);
    table(memory->surround_headphone_fir, older.surround_headphone_fir,
          decltype(D::surround_headphone_fir_dirty)::mask);
    table(memory->surround_speaker_iir, older.surround_speaker_iir,
          decltype(D::surround_speaker_iir_dirty)::mask);
    table(memory->surround_headphone_iir, older.surround_headphone_iir,
          decltype(D::surround_headphone_iir_dirty)::mask);
    ParseConfig(*memory);
}

} // namespace AudioCore::HLE
