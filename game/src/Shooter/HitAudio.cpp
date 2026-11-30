#include <SDL3/SDL_filesystem.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <miniaudio.h>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/App.hpp"
#include "Audio/AudioEngine.hpp"
#include "Shooter/HitAudio.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto SAMPLE_RATE = 48000u;
constexpr auto PEAK_LEVEL = 0.9f;
constexpr auto TWO_PI = 2.0f * std::numbers::pi_v<f32>;
constexpr auto COMBO_WINDOW = 0.6;
constexpr auto BODY_MIN_INTERVAL = 0.035;
constexpr auto MAX_COMBO_STEPS = 8;
constexpr auto GAME_SOUND_COUNT = static_cast<usize>(GameSound::Count);
constexpr auto SPATIAL_MIN_DISTANCE = 3.0f;
constexpr auto SPATIAL_MAX_DISTANCE = 60.0f;

constexpr auto GAME_SOUND_NAMES = std::array<std::string_view, GAME_SOUND_COUNT>{
  "fire_repeater",
  "fire_maw",
  "fire_launcher",
  "fire_needle",
  "fire_tendril",
  "explosion",
  "rocket_flight",
  "footstep",
  "jump",
  "land",
  "jump_pad",
  "speed_pad",
  "pickup_health",
  "pickup_armor",
  "pickup_weapon",
  "pickup_mega",
  "powerup_spawn",
  "hurt",
  "death",
  "respawn",
  "weapon_switch",
  "empty_click",
  "fire_mortar",
  "grenade_bounce",
  "fire_nova",
};

struct ToneDesc {
  f32 start = 0.0f;
  f32 freq_start = 0.0f;
  f32 freq_end = 0.0f;
  f32 sweep_tau = 0.0f;
  f32 vibrato_hz = 0.0f;
  f32 vibrato_depth = 0.0f;
  f32 attack = 0.0f;
  f32 decay = 0.0f;
  f32 gain = 0.0f;
};

struct GameVoice {
  ma_audio_buffer buffer = {};
  ma_sound sound = {};

  GameVoice() = default;
  GameVoice(const GameVoice&) = delete;
  auto operator=(const GameVoice&) -> GameVoice& = delete;
};

using GameVoices = std::vector<std::unique_ptr<GameVoice>>;

static auto seconds_to_frames(f32 seconds) -> usize {
  return static_cast<usize>(seconds * static_cast<f32>(SAMPLE_RATE));
}

static auto make_noise(usize count, u32 seed) -> std::vector<f32> {
  auto noise = std::vector<f32>(count);
  auto state = seed;
  for (auto& sample : noise) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    sample = static_cast<f32>(state) / 2147483648.0f - 1.0f;
  }

  return noise;
}

static auto low_pass(std::span<f32> samples, f32 cutoff_hz) -> void {
  const auto coefficient = 1.0f - std::exp(-TWO_PI * cutoff_hz / static_cast<f32>(SAMPLE_RATE));
  auto state = 0.0f;
  for (auto& sample : samples) {
    state += coefficient * (sample - state);
    sample = state;
  }
}

static auto high_pass(std::span<f32> samples, f32 cutoff_hz) -> void {
  const auto coefficient = 1.0f - std::exp(-TWO_PI * cutoff_hz / static_cast<f32>(SAMPLE_RATE));
  auto state = 0.0f;
  for (auto& sample : samples) {
    state += coefficient * (sample - state);
    sample -= state;
  }
}

static auto soft_clip(std::span<f32> samples, f32 drive) -> void {
  for (auto& sample : samples) {
    sample = std::tanh(drive * sample);
  }
}

static auto fade_out(std::span<f32> samples, f32 seconds) -> void {
  const auto fade_frames = std::min(seconds_to_frames(seconds), samples.size());
  const auto first = samples.size() - fade_frames;
  for (usize i = 0; i < fade_frames; i++) {
    samples[first + i] *= 1.0f - static_cast<f32>(i + 1) / static_cast<f32>(fade_frames);
  }
}

static auto add_into(std::span<f32> out, std::span<const f32> in, f32 gain) -> void {
  const auto count = std::min(out.size(), in.size());
  for (usize i = 0; i < count; i++) {
    out[i] += in[i] * gain;
  }
}

static auto add_tone(std::span<f32> out, const ToneDesc& tone) -> void {
  const auto first = seconds_to_frames(tone.start);
  const auto sample_rate = static_cast<f32>(SAMPLE_RATE);
  const auto total = static_cast<f32>(out.size()) / sample_rate;
  auto phase = 0.0f;
  for (usize i = first; i < out.size(); i++) {
    const auto t = static_cast<f32>(i - first) / sample_rate;
    if (t > tone.decay * 12.0f) {
      break;
    }

    auto freq = 0.0f;
    if (tone.sweep_tau > 0.0f) {
      freq = tone.freq_end + (tone.freq_start - tone.freq_end) * std::exp(-t / tone.sweep_tau);
    } else {
      freq = tone.freq_start + (tone.freq_end - tone.freq_start) * (t / total);
    }

    if (tone.vibrato_hz > 0.0f) {
      freq *= 1.0f + tone.vibrato_depth * std::sin(TWO_PI * tone.vibrato_hz * t);
    }

    phase += TWO_PI * freq / sample_rate;
    const auto attack = tone.attack > 0.0f ? std::min(t / tone.attack, 1.0f) : 1.0f;
    out[i] += std::sin(phase) * attack * std::exp(-t / tone.decay) * tone.gain;
  }
}

static auto add_burst(std::span<f32> out, std::span<const f32> noise, f32 start, f32 decay, f32 gain) -> void {
  const auto first = seconds_to_frames(start);
  const auto sample_rate = static_cast<f32>(SAMPLE_RATE);
  for (usize i = first; i < out.size() && i < noise.size(); i++) {
    const auto t = static_cast<f32>(i - first) / sample_rate;
    if (t > decay * 12.0f) {
      break;
    }

    out[i] += noise[i] * std::exp(-t / decay) * gain;
  }
}

static auto feedback_echo(std::span<const f32> in, f32 delay_seconds, f32 feedback, f32 cutoff_hz) -> std::vector<f32> {
  auto wet = std::vector<f32>(in.size(), 0.0f);
  const auto delay = seconds_to_frames(delay_seconds);
  const auto coefficient = 1.0f - std::exp(-TWO_PI * cutoff_hz / static_cast<f32>(SAMPLE_RATE));
  auto state = 0.0f;
  for (usize i = delay; i < in.size(); i++) {
    state += coefficient * (wet[i - delay] - state);
    wet[i] = in[i - delay] + feedback * state;
  }

  return wet;
}

static auto normalize(std::span<f32> samples) -> void {
  auto peak = 0.0f;
  for (const auto sample : samples) {
    peak = std::max(peak, std::abs(sample));
  }

  if (peak <= 0.0f) {
    return;
  }

  const auto scale = PEAK_LEVEL / peak;
  for (auto& sample : samples) {
    sample *= scale;
  }
}

static auto rms(std::span<const f32> samples) -> f32 {
  if (samples.empty()) {
    return 0.0f;
  }

  auto sum = 0.0f;
  for (const auto sample : samples) {
    sum += sample * sample;
  }

  return std::sqrt(sum / static_cast<f32>(samples.size()));
}

static auto synth_body() -> std::vector<f32> {
  auto out = std::vector<f32>(seconds_to_frames(0.14f), 0.0f);

  add_tone(out, {.freq_start = 170.0f, .freq_end = 75.0f, .sweep_tau = 0.030f, .decay = 0.045f, .gain = 1.0f});
  add_tone(out, {.freq_start = 320.0f, .freq_end = 240.0f, .sweep_tau = 0.030f, .decay = 0.022f, .gain = 0.45f});

  auto noise = make_noise(out.size(), 0x9e3779b9u);
  low_pass(noise, 1800.0f);
  high_pass(noise, 250.0f);
  add_burst(out, noise, 0.0f, 0.018f, 0.6f);
  add_burst(out, noise, 0.009f, 0.012f, 0.35f);

  soft_clip(out, 1.6f);
  fade_out(out, 0.005f);
  normalize(out);
  return out;
}

static auto synth_headshot() -> std::vector<f32> {
  const auto count = seconds_to_frames(0.5f);
  auto high = std::vector<f32>(count, 0.0f);
  auto low = std::vector<f32>(count, 0.0f);

  constexpr auto partial_freqs = std::array{2150.0f, 3320.0f, 4710.0f, 6240.0f, 7890.0f, 9400.0f};
  constexpr auto partial_decays = std::array{0.140f, 0.110f, 0.090f, 0.070f, 0.055f, 0.040f};
  constexpr auto partial_gains = std::array{0.5f, 0.42f, 0.34f, 0.26f, 0.2f, 0.14f};
  for (usize i = 0; i < partial_freqs.size(); i++) {
    add_tone(
      high,
      {.freq_start = partial_freqs[i],
       .freq_end = partial_freqs[i] * 0.97f,
       .sweep_tau = partial_decays[i],
       .decay = partial_decays[i],
       .gain = partial_gains[i]}
    );

    if (i < 3) {
      add_tone(
        high,
        {.freq_start = partial_freqs[i] * 1.017f,
         .freq_end = partial_freqs[i] * 1.017f * 0.97f,
         .sweep_tau = partial_decays[i],
         .decay = partial_decays[i],
         .gain = partial_gains[i] * 0.5f}
      );
    }
  }

  auto noise = make_noise(count, 0x85ebca6bu);
  high_pass(noise, 3500.0f);
  add_burst(high, noise, 0.0f, 0.006f, 0.8f);
  add_burst(high, noise, 0.038f, 0.005f, 0.3f);
  add_burst(high, noise, 0.071f, 0.005f, 0.18f);

  add_tone(
    low,
    {.freq_start = 62.0f, .freq_end = 41.0f, .sweep_tau = 0.060f, .attack = 0.004f, .decay = 0.190f, .gain = 1.1f}
  );
  add_tone(low, {.freq_start = 190.0f, .freq_end = 190.0f, .sweep_tau = 1.0f, .decay = 0.040f, .gain = 0.5f});
  soft_clip(low, 1.3f);

  add_into(high, low, 1.0f);
  fade_out(high, 0.010f);
  normalize(high);
  return high;
}

static auto synth_kill() -> std::vector<f32> {
  const auto count = seconds_to_frames(1.4f);
  auto dry = std::vector<f32>(count, 0.0f);

  auto noise = make_noise(count, 0xc2b2ae35u);
  high_pass(noise, 900.0f);
  low_pass(noise, 6000.0f);
  add_burst(dry, noise, 0.0f, 0.009f, 0.9f);
  add_tone(dry, {.freq_start = 1300.0f, .freq_end = 280.0f, .sweep_tau = 0.018f, .decay = 0.045f, .gain = 0.7f});

  constexpr auto chord_freqs = std::array{311.1f, 466.2f, 622.3f};
  constexpr auto chord_gains = std::array{0.16f, 0.12f, 0.09f};
  for (usize i = 0; i < chord_freqs.size(); i++) {
    add_tone(
      dry,
      {.freq_start = chord_freqs[i],
       .freq_end = chord_freqs[i],
       .vibrato_hz = 5.0f,
       .vibrato_depth = 0.006f,
       .attack = 0.060f,
       .decay = 0.500f,
       .gain = chord_gains[i]}
    );
  }

  const auto echo_a = feedback_echo(dry, 0.127f, 0.5f, 2400.0f);
  const auto echo_b = feedback_echo(dry, 0.211f, 0.38f, 1700.0f);
  auto out = dry;
  add_into(out, echo_a, 0.45f);
  add_into(out, echo_b, 0.45f);

  constexpr auto hum_freqs = std::array{46.0f, 47.6f, 69.0f};
  constexpr auto hum_gains = std::array{0.9f, 0.6f, 0.45f};
  for (usize i = 0; i < hum_freqs.size(); i++) {
    add_tone(
      out,
      {.freq_start = hum_freqs[i],
       .freq_end = hum_freqs[i] * 0.88f,
       .attack = 0.025f,
       .decay = 0.600f,
       .gain = hum_gains[i]}
    );
  }

  soft_clip(out, 1.2f);
  fade_out(out, 0.120f);
  normalize(out);
  return out;
}

static auto silence(f32 seconds) -> std::vector<f32> {
  return std::vector<f32>(seconds_to_frames(seconds), 0.0f);
}

static auto band_noise(usize count, u32 seed, f32 low_hz, f32 high_hz) -> std::vector<f32> {
  auto noise = make_noise(count, seed);
  high_pass(noise, low_hz);
  low_pass(noise, high_hz);
  return noise;
}

static auto fade_in(std::span<f32> samples, f32 seconds) -> void {
  const auto fade_frames = std::min(seconds_to_frames(seconds), samples.size());
  for (usize i = 0; i < fade_frames; i++) {
    samples[i] *= static_cast<f32>(i) / static_cast<f32>(fade_frames);
  }
}

static auto finish(std::span<f32> samples, f32 fade_seconds) -> void {
  fade_out(samples, fade_seconds);
  normalize(samples);
}

static auto add_partial(std::span<f32> out, f32 start, f32 freq, f32 decay, f32 gain) -> void {
  add_tone(
    out,
    {.start = start, .freq_start = freq, .freq_end = freq, .attack = 0.002f, .decay = decay, .gain = gain}
  );
}

static auto amplitude_modulate(std::span<f32> samples, f32 rate_hz, f32 depth, f32 sharpness) -> void {
  const auto sample_rate = static_cast<f32>(SAMPLE_RATE);
  const auto norm = std::tanh(sharpness);
  for (usize i = 0; i < samples.size(); i++) {
    const auto wave = std::tanh(sharpness * std::sin(TWO_PI * rate_hz * static_cast<f32>(i) / sample_rate)) / norm;
    samples[i] *= 1.0f - depth + depth * (0.5f + 0.5f * wave);
  }
}

static auto shape_bell(std::span<f32> samples, f32 peak_seconds) -> void {
  if (samples.size() < 3) {
    return;
  }

  const auto size = static_cast<f32>(samples.size());
  const auto peak = std::clamp(peak_seconds * static_cast<f32>(SAMPLE_RATE), 1.0f, size - 1.0f);
  constexpr auto half_pi = 0.5f * std::numbers::pi_v<f32>;
  for (usize i = 0; i < samples.size(); i++) {
    const auto position = static_cast<f32>(i);
    const auto envelope = position < peak ? std::sin(half_pi * position / peak)
                                          : std::cos(half_pi * (position - peak) / (size - peak));
    samples[i] *= envelope * envelope;
  }
}

static auto sweep_low_pass(std::span<f32> samples, f32 start_hz, f32 end_hz) -> void {
  const auto count = static_cast<f32>(samples.size());
  auto state = 0.0f;
  for (usize i = 0; i < samples.size(); i++) {
    const auto cutoff = start_hz * std::pow(end_hz / start_hz, static_cast<f32>(i) / count);
    state += (1.0f - std::exp(-TWO_PI * cutoff / static_cast<f32>(SAMPLE_RATE))) * (samples[i] - state);
    samples[i] = state;
  }
}

static auto sweep_band_pass(std::span<f32> samples, f32 start_hz, f32 end_hz) -> void {
  const auto count = static_cast<f32>(samples.size());
  auto fast = 0.0f;
  auto slow = 0.0f;
  for (usize i = 0; i < samples.size(); i++) {
    const auto cutoff = start_hz * std::pow(end_hz / start_hz, static_cast<f32>(i) / count);
    fast += (1.0f - std::exp(-TWO_PI * cutoff / static_cast<f32>(SAMPLE_RATE))) * (samples[i] - fast);
    slow += (1.0f - std::exp(-TWO_PI * cutoff * 0.5f / static_cast<f32>(SAMPLE_RATE))) * (fast - slow);
    samples[i] = fast - slow;
  }
}

static auto synth_fire_repeater() -> std::vector<f32> {
  auto out = silence(0.16f);

  add_tone(
    out,
    {.freq_start = 900.0f, .freq_end = 180.0f, .sweep_tau = 0.025f, .attack = 0.001f, .decay = 0.060f, .gain = 0.8f}
  );
  add_partial(out, 0.0f, 110.0f, 0.040f, 0.9f);

  const auto crack = band_noise(out.size(), 0x1b873593u, 600.0f, 5000.0f);
  add_burst(out, crack, 0.0f, 0.014f, 1.6f);

  finish(out, 0.004f);
  return out;
}

static auto synth_fire_maw() -> std::vector<f32> {
  auto out = silence(0.42f);

  auto thump = silence(0.42f);
  add_tone(
    thump,
    {.freq_start = 140.0f, .freq_end = 45.0f, .sweep_tau = 0.040f, .attack = 0.002f, .decay = 0.120f, .gain = 1.4f}
  );
  soft_clip(thump, 2.0f);

  auto growl = silence(0.42f);
  for (usize i = 1; i <= 5; i++) {
    const auto harmonic = static_cast<f32>(i);
    add_partial(growl, 0.0f, 62.0f * harmonic, 0.180f, 1.0f / harmonic);
  }

  amplitude_modulate(growl, 28.0f, 0.5f, 1.0f);

  const auto blast = band_noise(out.size(), 0x2545f491u, 200.0f, 7000.0f);
  add_burst(out, blast, 0.0f, 0.055f, 1.4f);
  add_into(out, thump, 1.0f);
  add_into(out, growl, 0.6f);

  finish(out, 0.020f);
  return out;
}

static auto synth_fire_launcher() -> std::vector<f32> {
  auto out = silence(0.5f);

  add_tone(
    out,
    {.freq_start = 220.0f, .freq_end = 38.0f, .sweep_tau = 0.090f, .attack = 0.004f, .decay = 0.220f, .gain = 1.2f}
  );

  auto air = silence(0.5f);
  const auto air_noise = band_noise(air.size(), 0x6a09e667u, 80.0f, 1200.0f);
  add_burst(air, air_noise, 0.0f, 0.200f, 3.0f);
  fade_in(air, 0.030f);
  add_into(out, air, 1.0f);

  add_partial(out, 0.0f, 730.0f, 0.035f, 0.25f);
  add_partial(out, 0.0f, 1150.0f, 0.035f, 0.2f);

  finish(out, 0.030f);
  return out;
}

static auto synth_fire_needle() -> std::vector<f32> {
  auto dry = silence(0.75f);

  auto chirp = silence(0.012f);
  add_tone(chirp, {.freq_start = 400.0f, .freq_end = 4000.0f, .decay = 10.0f, .gain = 0.5f});
  fade_in(chirp, 0.002f);
  fade_out(chirp, 0.002f);
  add_into(dry, chirp, 1.0f);

  auto crack = make_noise(dry.size(), 0x3c6ef372u);
  high_pass(crack, 2500.0f);
  add_burst(dry, crack, 0.012f, 0.008f, 1.2f);

  add_tone(
    dry,
    {.start = 0.012f,
     .freq_start = 3200.0f,
     .freq_end = 520.0f,
     .sweep_tau = 0.070f,
     .attack = 0.002f,
     .decay = 0.260f,
     .gain = 0.8f}
  );

  add_partial(dry, 0.012f, 1870.0f, 0.400f, 0.12f);
  add_partial(dry, 0.012f, 1873.5f, 0.400f, 0.1f);
  add_partial(dry, 0.012f, 2811.0f, 0.400f, 0.08f);
  add_partial(dry, 0.012f, 2815.0f, 0.400f, 0.06f);

  const auto echo = feedback_echo(dry, 0.083f, 0.35f, 5000.0f);
  auto out = dry;
  add_into(out, echo, 0.7f);

  finish(out, 0.060f);
  return out;
}

static auto synth_fire_tendril() -> std::vector<f32> {
  auto out = silence(0.09f);

  auto crackle = silence(0.09f);
  const auto noise = band_noise(out.size(), 0x78dde6e4u, 1500.0f, 9000.0f);
  add_burst(crackle, noise, 0.0f, 0.035f, 2.0f);
  amplitude_modulate(crackle, 120.0f, 1.0f, 4.0f);
  add_into(out, crackle, 1.0f);

  for (usize i = 0; i < 3; i++) {
    const auto harmonic = static_cast<f32>(2 * i + 1);
    add_partial(out, 0.0f, 240.0f * harmonic, 0.050f, 0.5f / harmonic);
  }

  fade_in(out, 0.001f);
  finish(out, 0.001f);
  return out;
}

static auto synth_fire_mortar() -> std::vector<f32> {
  auto out = silence(0.45f);

  add_tone(
    out,
    {.freq_start = 150.0f, .freq_end = 55.0f, .sweep_tau = 0.050f, .attack = 0.002f, .decay = 0.120f, .gain = 1.3f}
  );
  add_partial(out, 0.0f, 92.0f, 0.090f, 0.5f);

  auto whoosh = silence(0.45f);
  const auto whoosh_noise = band_noise(whoosh.size(), 0x3956c25bu, 200.0f, 1800.0f);
  add_burst(whoosh, whoosh_noise, 0.0f, 0.150f, 2.0f);
  sweep_low_pass(whoosh, 1800.0f, 250.0f);
  fade_in(whoosh, 0.020f);
  add_into(out, whoosh, 0.8f);

  finish(out, 0.040f);
  return out;
}

static auto synth_grenade_bounce() -> std::vector<f32> {
  auto out = silence(0.16f);

  add_partial(out, 0.0f, 640.0f, 0.030f, 0.6f);
  add_partial(out, 0.0f, 1430.0f, 0.020f, 0.35f);
  add_partial(out, 0.0f, 2310.0f, 0.012f, 0.2f);

  auto click = silence(0.16f);
  const auto click_noise = band_noise(click.size(), 0x59f111f1u, 1200.0f, 7000.0f);
  add_burst(click, click_noise, 0.0f, 0.008f, 1.5f);
  add_into(out, click, 0.5f);

  finish(out, 0.020f);
  return out;
}

static auto synth_fire_nova() -> std::vector<f32> {
  auto out = silence(0.16f);

  add_tone(
    out,
    {.freq_start = 2600.0f, .freq_end = 620.0f, .sweep_tau = 0.030f, .attack = 0.001f, .decay = 0.055f, .gain = 1.0f}
  );
  add_partial(out, 0.0f, 1240.0f, 0.040f, 0.35f);

  auto fizz = silence(0.16f);
  const auto fizz_noise = band_noise(fizz.size(), 0x923f82a4u, 3000.0f, 10000.0f);
  add_burst(fizz, fizz_noise, 0.0f, 0.018f, 1.2f);
  add_into(out, fizz, 0.5f);

  fade_in(out, 0.001f);
  finish(out, 0.020f);
  return out;
}

static auto synth_explosion() -> std::vector<f32> {
  auto dry = silence(1.1f);

  auto boom = silence(1.1f);
  add_tone(
    boom,
    {.freq_start = 90.0f, .freq_end = 28.0f, .sweep_tau = 0.120f, .attack = 0.004f, .decay = 0.420f, .gain = 1.2f}
  );
  soft_clip(boom, 2.0f);
  add_into(dry, boom, 1.0f);

  auto rumble = band_noise(dry.size(), 0x1f83d9abu, 60.0f, 3500.0f);
  sweep_low_pass(rumble, 3500.0f, 400.0f);
  add_burst(dry, rumble, 0.0f, 0.260f, 2.5f);

  auto grain_noise = make_noise(dry.size(), 0x5be0cd19u);
  high_pass(grain_noise, 600.0f);
  const auto randoms = make_noise(42, 0x9b05688cu);
  auto grain_times = std::array<f32, 14>{};
  for (usize i = 0; i < grain_times.size(); i++) {
    grain_times[i] = 0.060f + 0.640f * (0.5f + 0.5f * randoms[i]);
  }

  std::ranges::sort(grain_times);
  for (usize i = 0; i < grain_times.size(); i++) {
    const auto length = 0.002f + 0.003f * (0.5f + 0.5f * randoms[14 + i]);
    const auto gain = 1.2f * (1.0f - static_cast<f32>(i) / static_cast<f32>(grain_times.size()));
    add_burst(dry, grain_noise, grain_times[i], length * 0.4f, gain);
  }

  const auto echo = feedback_echo(dry, 0.171f, 0.4f, 1500.0f);
  auto out = dry;
  add_into(out, echo, 0.5f);

  finish(out, 0.200f);
  return out;
}

static auto synth_rocket_flight() -> std::vector<f32> {
  auto out = band_noise(seconds_to_frames(0.35f), 0x428a2f98u, 700.0f, 3200.0f);
  amplitude_modulate(out, 34.0f, 0.5f, 1.0f);
  fade_in(out, 0.020f);

  finish(out, 0.060f);
  return out;
}

static auto synth_footstep() -> std::vector<f32> {
  auto out = silence(0.11f);

  add_tone(
    out,
    {.freq_start = 120.0f, .freq_end = 70.0f, .sweep_tau = 0.020f, .attack = 0.001f, .decay = 0.028f, .gain = 1.0f}
  );

  const auto scuff = band_noise(out.size(), 0x71374491u, 300.0f, 2600.0f);
  add_burst(out, scuff, 0.0f, 0.016f, 1.2f);

  finish(out, 0.010f);
  return out;
}

static auto synth_jump() -> std::vector<f32> {
  auto out = silence(0.12f);

  auto whoosh = make_noise(out.size(), 0xb5c0fbcfu);
  sweep_band_pass(whoosh, 500.0f, 1800.0f);
  shape_bell(whoosh, 0.05f);
  add_into(out, whoosh, 3.0f);

  add_partial(out, 0.0f, 95.0f, 0.030f, 0.5f);

  finish(out, 0.010f);
  return out;
}

static auto synth_land() -> std::vector<f32> {
  auto out = silence(0.16f);

  add_tone(
    out,
    {.freq_start = 110.0f, .freq_end = 55.0f, .sweep_tau = 0.030f, .attack = 0.001f, .decay = 0.050f, .gain = 1.0f}
  );

  const auto scuff = band_noise(out.size(), 0xe9b5dba5u, 200.0f, 1800.0f);
  add_burst(out, scuff, 0.0f, 0.025f, 1.5f);

  finish(out, 0.015f);
  return out;
}

static auto synth_jump_pad() -> std::vector<f32> {
  auto out = silence(0.55f);

  add_tone(
    out,
    {.freq_start = 180.0f, .freq_end = 1400.0f, .sweep_tau = 0.080f, .attack = 0.010f, .decay = 0.300f, .gain = 0.8f}
  );
  add_tone(
    out,
    {.freq_start = 270.0f, .freq_end = 2100.0f, .sweep_tau = 0.080f, .attack = 0.010f, .decay = 0.300f, .gain = 0.4f}
  );

  auto air = band_noise(out.size(), 0x3956c25bu, 1000.0f, 6000.0f);
  shape_bell(air, 0.120f);
  add_into(out, air, 1.5f);

  add_partial(out, 0.0f, 70.0f, 0.060f, 1.0f);

  finish(out, 0.040f);
  return out;
}

static auto synth_speed_pad() -> std::vector<f32> {
  auto out = silence(0.35f);

  add_tone(
    out,
    {.freq_start = 300.0f, .freq_end = 2400.0f, .sweep_tau = 0.040f, .attack = 0.005f, .decay = 0.200f, .gain = 0.7f}
  );
  add_tone(
    out,
    {.freq_start = 306.0f, .freq_end = 2448.0f, .sweep_tau = 0.040f, .attack = 0.005f, .decay = 0.200f, .gain = 0.5f}
  );

  auto swish = band_noise(out.size(), 0x59f111f1u, 2000.0f, 8000.0f);
  shape_bell(swish, 0.100f);
  add_into(out, swish, 1.2f);

  finish(out, 0.030f);
  return out;
}

static auto synth_pickup_health() -> std::vector<f32> {
  auto out = silence(0.3f);

  add_partial(out, 0.0f, 660.0f, 0.180f, 0.6f);
  add_partial(out, 0.0f, 1320.0f, 0.180f, 0.15f);
  add_partial(out, 0.070f, 831.0f, 0.180f, 0.6f);
  add_partial(out, 0.070f, 1662.0f, 0.180f, 0.15f);

  finish(out, 0.030f);
  return out;
}

static auto synth_pickup_armor() -> std::vector<f32> {
  auto out = silence(0.3f);

  constexpr auto clink_freqs = std::array{1240.0f, 1810.0f, 2630.0f};
  constexpr auto clink_gains = std::array{0.5f, 0.4f, 0.3f};
  for (usize i = 0; i < clink_freqs.size(); i++) {
    add_partial(out, 0.0f, clink_freqs[i], 0.090f, clink_gains[i]);
  }

  add_partial(out, 0.0f, 210.0f, 0.040f, 0.8f);

  finish(out, 0.030f);
  return out;
}

static auto synth_pickup_weapon() -> std::vector<f32> {
  auto out = silence(0.45f);

  add_partial(out, 0.0f, 160.0f, 0.060f, 1.0f);

  const auto click = band_noise(out.size(), 0x923f82a4u, 1000.0f, 5000.0f);
  add_burst(out, click, 0.0f, 0.010f, 1.5f);

  add_partial(out, 0.090f, 392.0f, 0.200f, 0.5f);
  add_partial(out, 0.140f, 587.0f, 0.200f, 0.5f);

  finish(out, 0.040f);
  return out;
}

static auto synth_pickup_mega() -> std::vector<f32> {
  auto dry = silence(1.0f);

  constexpr auto bell_freqs = std::array{330.0f, 415.0f, 494.0f, 660.0f};
  constexpr auto bell_starts = std::array{0.0f, 0.090f, 0.180f, 0.270f};
  for (usize i = 0; i < bell_freqs.size(); i++) {
    add_partial(dry, bell_starts[i], bell_freqs[i], 0.450f, 0.5f);
    add_partial(dry, bell_starts[i], bell_freqs[i] * 1.5f, 0.450f, 0.25f);
  }

  add_tone(dry, {.freq_start = 55.0f, .freq_end = 55.0f, .attack = 0.400f, .decay = 0.500f, .gain = 0.6f});

  const auto echo = feedback_echo(dry, 0.140f, 0.4f, 3000.0f);
  auto out = dry;
  add_into(out, echo, 0.6f);

  finish(out, 0.150f);
  return out;
}

static auto synth_powerup_spawn() -> std::vector<f32> {
  auto dry = silence(1.3f);

  constexpr auto ratios = std::array{1.0f, 2.0f, 2.76f, 5.4f, 8.9f};
  constexpr auto decays = std::array{1.1f, 1.1f, 0.8f, 0.5f, 0.3f};
  constexpr auto gains = std::array{1.0f, 0.6f, 0.45f, 0.3f, 0.2f};
  auto bell = silence(1.3f);
  for (usize i = 0; i < ratios.size(); i++) {
    add_partial(bell, 0.0f, 233.0f * ratios[i], decays[i], gains[i]);
  }

  amplitude_modulate(bell, 3.0f, 0.3f, 1.0f);
  add_into(dry, bell, 1.0f);

  const auto echo = feedback_echo(dry, 0.233f, 0.5f, 2500.0f);
  auto out = dry;
  add_into(out, echo, 0.6f);

  finish(out, 0.200f);
  return out;
}

static auto synth_hurt() -> std::vector<f32> {
  auto out = silence(0.2f);

  add_tone(
    out,
    {.freq_start = 130.0f, .freq_end = 60.0f, .sweep_tau = 0.030f, .attack = 0.002f, .decay = 0.060f, .gain = 1.0f}
  );

  const auto thud = band_noise(out.size(), 0xab1c5ed5u, 400.0f, 2000.0f);
  add_burst(out, thud, 0.0f, 0.030f, 1.5f);

  add_partial(out, 0.0f, 370.0f, 0.090f, 0.25f);
  add_partial(out, 0.0f, 392.0f, 0.090f, 0.25f);

  finish(out, 0.020f);
  return out;
}

static auto synth_death() -> std::vector<f32> {
  auto out = silence(1.0f);
  const auto sample_rate = static_cast<f32>(SAMPLE_RATE);

  auto phase = 0.0f;
  for (usize i = 0; i < out.size(); i++) {
    const auto t = static_cast<f32>(i) / sample_rate;
    const auto progress = std::min(t / 0.8f, 1.0f);
    const auto freq = 220.0f * std::pow(0.25f, progress);
    const auto vibrato_depth = 0.004f + 0.030f * progress;
    phase += TWO_PI * freq * (1.0f + vibrato_depth * std::sin(TWO_PI * 7.0f * t)) / sample_rate;

    auto sample = 0.0f;
    for (usize harmonic = 1; harmonic <= 4; harmonic++) {
      const auto order = static_cast<f32>(harmonic);
      sample += std::sin(order * phase) / order;
    }

    out[i] = sample * std::min(t / 0.050f, 1.0f) * 0.6f;
  }

  auto swell = band_noise(out.size(), 0xd807aa98u, 80.0f, 600.0f);
  shape_bell(swell, 0.500f);
  add_into(out, swell, 2.0f);

  finish(out, 0.300f);
  return out;
}

static auto synth_respawn() -> std::vector<f32> {
  auto out = silence(0.6f);

  auto shimmer = silence(0.6f);
  add_tone(shimmer, {.freq_start = 220.0f, .freq_end = 880.0f, .attack = 0.010f, .decay = 10.0f, .gain = 0.6f});
  add_tone(shimmer, {.freq_start = 440.0f, .freq_end = 1760.0f, .attack = 0.010f, .decay = 10.0f, .gain = 0.3f});
  shape_bell(shimmer, 0.300f);
  add_into(out, shimmer, 1.0f);

  auto air = band_noise(out.size(), 0x12835b01u, 3000.0f, 9000.0f);
  shape_bell(air, 0.250f);
  add_into(out, air, 1.5f);

  finish(out, 0.050f);
  return out;
}

static auto synth_weapon_switch() -> std::vector<f32> {
  auto out = silence(0.14f);

  const auto clicks = band_noise(out.size(), 0x243185beu, 800.0f, 4000.0f);
  add_burst(out, clicks, 0.0f, 0.005f, 2.0f);
  add_burst(out, clicks, 0.060f, 0.005f, 1.6f);
  add_partial(out, 0.0f, 180.0f, 0.030f, 0.6f);

  finish(out, 0.010f);
  return out;
}

static auto synth_empty_click() -> std::vector<f32> {
  auto out = silence(0.06f);

  const auto click = band_noise(out.size(), 0x550c7dc3u, 1500.0f, 6000.0f);
  add_burst(out, click, 0.0f, 0.004f, 1.5f);
  add_partial(out, 0.0f, 900.0f, 0.008f, 0.4f);

  finish(out, 0.005f);
  return out;
}

static auto synth_game_sound(GameSound sound) -> std::vector<f32> {
  switch (sound) {
    case GameSound::FireRepeater : return synth_fire_repeater();
    case GameSound::FireMaw      : return synth_fire_maw();
    case GameSound::FireLauncher : return synth_fire_launcher();
    case GameSound::FireNeedle   : return synth_fire_needle();
    case GameSound::FireTendril  : return synth_fire_tendril();
    case GameSound::FireMortar   : return synth_fire_mortar();
    case GameSound::GrenadeBounce: return synth_grenade_bounce();
    case GameSound::FireNova     : return synth_fire_nova();
    case GameSound::Explosion    : return synth_explosion();
    case GameSound::RocketFlight : return synth_rocket_flight();
    case GameSound::Footstep     : return synth_footstep();
    case GameSound::Jump         : return synth_jump();
    case GameSound::Land         : return synth_land();
    case GameSound::JumpPad      : return synth_jump_pad();
    case GameSound::SpeedPad     : return synth_speed_pad();
    case GameSound::PickupHealth : return synth_pickup_health();
    case GameSound::PickupArmor  : return synth_pickup_armor();
    case GameSound::PickupWeapon : return synth_pickup_weapon();
    case GameSound::PickupMega   : return synth_pickup_mega();
    case GameSound::PowerupSpawn : return synth_powerup_spawn();
    case GameSound::Hurt         : return synth_hurt();
    case GameSound::Death        : return synth_death();
    case GameSound::Respawn      : return synth_respawn();
    case GameSound::WeaponSwitch : return synth_weapon_switch();
    case GameSound::EmptyClick   : return synth_empty_click();
    case GameSound::Count        : break;
  }

  return {};
}

static auto game_voice_count(GameSound sound) -> usize {
  switch (sound) {
    case GameSound::FireRepeater:
    case GameSound::FireTendril :
    case GameSound::FireNova    :
    case GameSound::Footstep    : return 6;
    default                     : return 4;
  }
}

static auto acquire_voice(GameVoices& voices, usize& next) -> GameVoice* {
  if (voices.empty()) {
    return nullptr;
  }

  auto* voice = voices[next].get();
  next = (next + 1) % voices.size();

  ma_sound_stop(&voice->sound);
  ma_sound_seek_to_pcm_frame(&voice->sound, 0);
  return voice;
}

static auto write_wav(const std::filesystem::path& path, std::span<const f32> samples) -> void {
  const auto data_bytes = static_cast<u32>(samples.size() * sizeof(i16));
  const auto put_u32 = [](std::ofstream& file, u32 value) { file.write(reinterpret_cast<const c8*>(&value), 4); };
  const auto put_u16 = [](std::ofstream& file, u16 value) { file.write(reinterpret_cast<const c8*>(&value), 2); };

  auto file = std::ofstream(path, std::ios::binary);
  if (!file) {
    OX_LOG_WARN("Couldn't write {}", path.string());
    return;
  }

  file.write("RIFF", 4);
  put_u32(file, 36 + data_bytes);
  file.write("WAVEfmt ", 8);
  put_u32(file, 16);
  put_u16(file, 1);
  put_u16(file, 1);
  put_u32(file, SAMPLE_RATE);
  put_u32(file, SAMPLE_RATE * sizeof(i16));
  put_u16(file, sizeof(i16));
  put_u16(file, 16);
  file.write("data", 4);
  put_u32(file, data_bytes);
  for (const auto sample : samples) {
    const auto value = static_cast<i16>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767.0f));
    put_u16(file, static_cast<u16>(value));
  }
}

struct HitAudio::Impl {
  struct Pool {
    std::vector<f32> samples = {};
    GameVoices voices = {};
    usize next = 0;
  };

  struct GamePool {
    std::vector<f32> samples = {};
    GameVoices flat_voices = {};
    GameVoices spatial_voices = {};
    usize next_flat = 0;
    usize next_spatial = 0;
  };

  ma_engine* engine = nullptr;
  std::array<Pool, static_cast<usize>(HitSound::Count)> pools = {};
  std::array<GamePool, GAME_SOUND_COUNT> game_pools = {};

  auto init_game_voices(this Impl& self, std::span<const f32> samples, usize count, bool is_spatial, GameVoices& voices)
    -> void {
    for (usize i = 0; i < count; i++) {
      auto voice = std::make_unique<GameVoice>();

      auto config = ma_audio_buffer_config_init(
        ma_format_f32,
        1,
        static_cast<ma_uint64>(samples.size()),
        samples.data(),
        nullptr
      );
      config.sampleRate = SAMPLE_RATE;
      if (ma_audio_buffer_init(&config, &voice->buffer) != MA_SUCCESS) {
        OX_LOG_WARN("Couldn't create a game sound buffer");
        continue;
      }

      const auto flags = static_cast<ma_uint32>(is_spatial ? 0 : MA_SOUND_FLAG_NO_SPATIALIZATION);
      const auto result = ma_sound_init_from_data_source(
        self.engine,
        reinterpret_cast<ma_data_source*>(&voice->buffer),
        flags,
        nullptr,
        &voice->sound
      );
      if (result != MA_SUCCESS) {
        OX_LOG_WARN("Couldn't create a game sound voice");
        ma_audio_buffer_uninit(&voice->buffer);
        continue;
      }

      if (is_spatial) {
        ma_sound_set_attenuation_model(&voice->sound, ma_attenuation_model_inverse);
        ma_sound_set_min_distance(&voice->sound, SPATIAL_MIN_DISTANCE);
        ma_sound_set_max_distance(&voice->sound, SPATIAL_MAX_DISTANCE);
        ma_sound_set_rolloff(&voice->sound, 1.0f);
        ma_sound_set_doppler_factor(&voice->sound, 0.0f);
      }

      voices.push_back(std::move(voice));
    }
  }

  auto init_game_pool(this Impl& self, GameSound sound, std::vector<f32> samples) -> void {
    auto& pool = self.game_pools[static_cast<usize>(sound)];
    pool.samples = std::move(samples);

    const auto count = game_voice_count(sound);
    self.init_game_voices(pool.samples, count, false, pool.flat_voices);
    self.init_game_voices(pool.samples, count, true, pool.spatial_voices);
  }

  auto play_flat(this Impl& self, GameSound sound, f32 volume, f32 pitch) -> void {
    auto& pool = self.game_pools[static_cast<usize>(sound)];
    auto* voice = acquire_voice(pool.flat_voices, pool.next_flat);
    if (voice == nullptr) {
      return;
    }

    ma_sound_set_volume(&voice->sound, volume);
    ma_sound_set_pitch(&voice->sound, pitch);
    ma_sound_start(&voice->sound);
  }

  auto play_spatial(this Impl& self, GameSound sound, glm::vec3 position, f32 volume, f32 pitch) -> void {
    auto& pool = self.game_pools[static_cast<usize>(sound)];
    auto* voice = acquire_voice(pool.spatial_voices, pool.next_spatial);
    if (voice == nullptr) {
      return;
    }

    ma_sound_set_position(&voice->sound, position.x, position.y, position.z);
    ma_sound_set_volume(&voice->sound, volume);
    ma_sound_set_pitch(&voice->sound, pitch);
    ma_sound_start(&voice->sound);
  }

  auto init_pool(this Impl& self, HitSound sound, std::vector<f32> samples, usize voice_count) -> void {
    auto& pool = self.pools[static_cast<usize>(sound)];
    pool.samples = std::move(samples);
    self.init_game_voices(pool.samples, voice_count, false, pool.voices);
  }

  auto play(this Impl& self, HitSound sound, f32 volume, f32 pitch) -> void {
    auto& pool = self.pools[static_cast<usize>(sound)];
    auto* voice = acquire_voice(pool.voices, pool.next);
    if (voice == nullptr) {
      return;
    }

    ma_sound_set_volume(&voice->sound, volume);
    ma_sound_set_pitch(&voice->sound, pitch);
    ma_sound_start(&voice->sound);
  }

  auto release(this Impl& self) -> void {
    for (auto& pool : self.pools) {
      for (auto& voice : pool.voices) {
        ma_sound_uninit(&voice->sound);
        ma_audio_buffer_uninit(&voice->buffer);
      }

      pool.voices.clear();
    }

    for (auto& pool : self.game_pools) {
      for (auto* voices : {&pool.flat_voices, &pool.spatial_voices}) {
        for (auto& voice : *voices) {
          ma_sound_uninit(&voice->sound);
          ma_audio_buffer_uninit(&voice->buffer);
        }

        voices->clear();
      }
    }

    self.engine = nullptr;
  }
};

HitAudio::HitAudio() = default;
HitAudio::HitAudio(HitAudio&&) noexcept = default;
auto HitAudio::operator=(HitAudio&&) noexcept -> HitAudio& = default;
HitAudio::~HitAudio() = default;

auto HitAudio::init(this HitAudio& self) -> void {
  ZoneScoped;

  self.shutdown();

  if (!App::has_mod<AudioEngine>()) {
    OX_LOG_WARN("No audio engine, hit sounds are disabled");
    return;
  }

  auto* engine = App::mod<AudioEngine>().get_engine();
  if (engine == nullptr) {
    OX_LOG_WARN("Audio engine isn't running, hit sounds are disabled");
    return;
  }

  auto body = synth_body();
  auto headshot = synth_headshot();
  auto kill = synth_kill();

  const auto log_sound = [](std::string_view name, std::span<const f32> samples) {
    OX_LOG_INFO(
      "Sound {}: {:.3f}s, rms {:.4f}",
      name,
      static_cast<f32>(samples.size()) / static_cast<f32>(SAMPLE_RATE),
      rms(samples)
    );
  };
  log_sound("body", body);
  log_sound("headshot", headshot);
  log_sound("kill", kill);

  auto game_samples = std::array<std::vector<f32>, GAME_SOUND_COUNT>{};
  for (usize i = 0; i < GAME_SOUND_COUNT; i++) {
    game_samples[i] = synth_game_sound(static_cast<GameSound>(i));
    log_sound(GAME_SOUND_NAMES[i], game_samples[i]);
  }

  if (std::getenv("OX_EXPORT_SFX") != nullptr) {
    const auto base_path = SDL_GetBasePath();
    const auto directory = (base_path != nullptr ? std::filesystem::path(base_path) : std::filesystem::current_path()) /
                           "Assets" / "audio" / "sfx";
    auto error = std::error_code();
    std::filesystem::create_directories(directory, error);
    write_wav(directory / "hit_body.wav", body);
    write_wav(directory / "hit_headshot.wav", headshot);
    write_wav(directory / "kill_confirm.wav", kill);
    for (usize i = 0; i < GAME_SOUND_COUNT; i++) {
      write_wav(directory / (std::string(GAME_SOUND_NAMES[i]) + ".wav"), game_samples[i]);
    }

    OX_LOG_INFO("Exported sounds to {}", directory.string());
  }

  self.impl = std::make_unique<Impl>();
  self.impl->engine = engine;
  ma_engine_set_volume(engine, self.master_volume);
  self.impl->init_pool(HitSound::Body, std::move(body), 6);
  self.impl->init_pool(HitSound::Headshot, std::move(headshot), 6);
  self.impl->init_pool(HitSound::Kill, std::move(kill), 2);
  for (usize i = 0; i < GAME_SOUND_COUNT; i++) {
    self.impl->init_game_pool(static_cast<GameSound>(i), std::move(game_samples[i]));
  }
}

auto HitAudio::shutdown(this HitAudio& self) -> void {
  ZoneScoped;

  if (self.impl) {
    self.impl->release();
    self.impl.reset();
  }
}

auto HitAudio::on_damage_dealt(this HitAudio& self, f32 damage, bool is_headshot, f64 now) -> void {
  const auto is_combo_hit = now - self.last_hit_time < COMBO_WINDOW;
  self.combo = is_combo_hit ? self.combo + 1 : 0;
  self.last_hit_time = now;

  if (!self.impl || !self.is_hit_sounds_enabled) {
    return;
  }

  if (!is_headshot && now - self.last_played_time < BODY_MIN_INTERVAL) {
    return;
  }

  self.last_played_time = now;

  const auto steps = static_cast<f32>(std::min(self.combo, MAX_COMBO_STEPS));
  if (is_headshot) {
    self.impl->play(HitSound::Headshot, 0.9f * self.sfx_volume, 1.0f + 0.03f * steps);
    return;
  }

  const auto volume = 0.55f + 0.35f * std::clamp(damage / 60.0f, 0.0f, 1.0f);
  self.impl->play(HitSound::Body, volume * self.sfx_volume, 1.0f + 0.045f * steps);
}

auto HitAudio::on_player_kill(this HitAudio& self, f64 now) -> void {
  self.combo = 0;
  self.last_hit_time = -100.0;
  self.last_played_time = now;

  if (self.impl && self.is_hit_sounds_enabled) {
    self.impl->play(HitSound::Kill, self.sfx_volume, 1.0f);
  }
}

auto HitAudio::play(this HitAudio& self, GameSound sound, f32 volume, f32 pitch) -> void {
  if (self.impl && sound != GameSound::Count) {
    self.impl->play_flat(sound, volume * self.sfx_volume, pitch);
  }
}

auto HitAudio::play_at(this HitAudio& self, GameSound sound, glm::vec3 position, f32 volume, f32 pitch) -> void {
  if (self.impl && sound != GameSound::Count) {
    self.impl->play_spatial(sound, position, volume * self.sfx_volume, pitch);
  }
}

auto HitAudio::set_master_volume(this HitAudio& self, f32 volume) -> void {
  self.master_volume = std::clamp(volume, 0.0f, 1.0f);
  if (self.impl) {
    ma_engine_set_volume(self.impl->engine, self.master_volume);
  }
}

auto HitAudio::set_sfx_volume(this HitAudio& self, f32 volume) -> void {
  self.sfx_volume = std::clamp(volume, 0.0f, 1.0f);
}

auto HitAudio::set_hit_sounds_enabled(this HitAudio& self, bool is_enabled) -> void {
  self.is_hit_sounds_enabled = is_enabled;
}

auto HitAudio::set_listener(this HitAudio& self, glm::vec3 position, glm::vec3 forward) -> void {
  if (!self.impl) {
    return;
  }

  auto* engine = self.impl->engine;
  ma_engine_listener_set_position(engine, 0, position.x, position.y, position.z);
  ma_engine_listener_set_direction(engine, 0, forward.x, forward.y, forward.z);
  ma_engine_listener_set_world_up(engine, 0, 0.0f, 1.0f, 0.0f);
}
} // namespace ox::shooter
