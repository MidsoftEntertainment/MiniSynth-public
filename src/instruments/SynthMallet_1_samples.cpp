#include "SynthMallet_1_samples.h"

PROGMEM
static const uint32_t sample_0_SynthMallet_1_JazzGuitLoop[128] = {
0x00000000,0xfd5cf64c,0xe773f8af,0xc6bfd27e,0xd09dc86a,0xd018d48f,0xbd67c6bf,0xbf17b94b,
0xe15fce30,0xfd67f273,0x0f800433,0x4c09280f,0x726e6b12,0x47735fc3,0x3d133b7c,0x3ba740c4,
0x137f2ae4,0xeec7fd2f,0xf708edf1,0xf87efda0,0xd2a4e758,0xc8a2c6cf,0xd423d033,0xc6c5d072,
0xb954bd1e,0xcdfcbeeb,0xf26ce181,0x0480fd43,0x2864100b,0x6b1c4c95,0x60937214,0x3b7c47d8,
0x40d33d23,0x2b2a3b98,0xfcaf1390,0xede3eec6,0xfd8bf67b,0xe6c9f85e,0xc6dcd2a4,0xd05ac839,
0xcfc8d401,0xbcfbc67e,0xbf55b944,0xe17ece5c,0xfd6af2a4,0x0ff40441,0x4c21287e,0x72ae6b99,
0x47ce6068,0x3d233b7f,0x3b9f40e2,0x13d12aeb,0xee83fd34,0xf6a5edbf,0xf8a7fd8b,0xd270e755,
0xc86ac6c5,0xd48fd0a2,0x0000cd4d,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
0x00000000,0x00000000,0x00000000,0x00000000,0x00000000,
};
static const AudioSynthWavetable::sample_data SynthMallet_1_samples[1] = {
	{
		(int16_t*)sample_0_SynthMallet_1_JazzGuitLoop, // sample
		true, // LOOP
		7, // LENGTH_BITS
		(1 << (32 - 7)) * WAVETABLE_CENTS_SHIFT(0) * 44100.0 / WAVETABLE_NOTE_TO_FREQUENCY(87) / AUDIO_SAMPLE_RATE_EXACT + 0.5, // PER_HERTZ_PHASE_INCREMENT
		((uint32_t)118 - 1) << (32 - 7), // MAX_PHASE
		((uint32_t)114 - 1) << (32 - 7), // LOOP_PHASE_END
		(((uint32_t)114 - 1) << (32 - 7)) - (((uint32_t)9 - 1) << (32 - 7)), // LOOP_PHASE_LENGTH
		uint16_t(UINT16_MAX * WAVETABLE_DECIBEL_SHIFT(0)), // INITIAL_ATTENUATION_SCALAR
		uint32_t(0.00 * AudioSynthWavetable::SAMPLES_PER_MSEC / AudioSynthWavetable::ENVELOPE_PERIOD + 0.5), // DELAY_COUNT
		uint32_t(1.00 * AudioSynthWavetable::SAMPLES_PER_MSEC / AudioSynthWavetable::ENVELOPE_PERIOD + 0.5), // ATTACK_COUNT
		uint32_t(0.00 * AudioSynthWavetable::SAMPLES_PER_MSEC / AudioSynthWavetable::ENVELOPE_PERIOD + 0.5), // HOLD_COUNT
		uint32_t(4999.09 * AudioSynthWavetable::SAMPLES_PER_MSEC / AudioSynthWavetable::ENVELOPE_PERIOD + 0.5), // DECAY_COUNT
		uint32_t(2000.00 * AudioSynthWavetable::SAMPLES_PER_MSEC / AudioSynthWavetable::ENVELOPE_PERIOD + 0.5), // RELEASE_COUNT
		int32_t((1.0 - WAVETABLE_DECIBEL_SHIFT(-96.0)) * AudioSynthWavetable::UNITY_GAIN), // SUSTAIN_MULT
		uint32_t(100.02 * AudioSynthWavetable::SAMPLES_PER_MSEC / (2 * AudioSynthWavetable::LFO_PERIOD)), // VIBRATO_DELAY
		uint32_t(8.2 * AudioSynthWavetable::LFO_PERIOD * (UINT32_MAX / AUDIO_SAMPLE_RATE_EXACT)), // VIBRATO_INCREMENT
		(WAVETABLE_CENTS_SHIFT(0) - 1.0) * 4, // VIBRATO_PITCH_COEFFICIENT_INITIAL
		(1.0 - WAVETABLE_CENTS_SHIFT(0)) * 4, // VIBRATO_COEFFICIENT_SECONDARY
		uint32_t(0.00 * AudioSynthWavetable::SAMPLES_PER_MSEC / (2 * AudioSynthWavetable::LFO_PERIOD)), // MODULATION_DELAY
		uint32_t(8.2 * AudioSynthWavetable::LFO_PERIOD * (UINT32_MAX / AUDIO_SAMPLE_RATE_EXACT)), // MODULATION_INCREMENT
		(WAVETABLE_CENTS_SHIFT(0) - 1.0) * 4, // MODULATION_PITCH_COEFFICIENT_INITIAL
		(1.0 - WAVETABLE_CENTS_SHIFT(0)) * 4, // MODULATION_PITCH_COEFFICIENT_SECOND
		int32_t(UINT16_MAX * (WAVETABLE_DECIBEL_SHIFT(0) - 1.0)) * 4, // MODULATION_AMPLITUDE_INITIAL_GAIN
		int32_t(UINT16_MAX * (1.0 - WAVETABLE_DECIBEL_SHIFT(0))) * 4, // MODULATION_AMPLITUDE_FINAL_GAIN
	},
};
static const uint8_t SynthMallet_1_ranges[] = {127, };

const AudioSynthWavetable::instrument_data SynthMallet_1 = {1, SynthMallet_1_ranges, SynthMallet_1_samples };

