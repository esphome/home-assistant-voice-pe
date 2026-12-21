import math

import esphome.codegen as cg
from esphome.components import audio, audio_dac, speaker
import esphome.config_validation as cv
from esphome.const import (
    CONF_AUDIO_DAC,
    CONF_BITS_PER_SAMPLE,
    CONF_FILTERS,
    CONF_FREQUENCY,
    CONF_GAIN,
    CONF_ID,
    CONF_NUM_CHANNELS,
    CONF_OUTPUT_SPEAKER,
    CONF_SAMPLE_RATE,
    PLATFORM_ESP32,
)
from esphome.types import ConfigType

from . import speaker_dsp_ns

AUTO_LOAD = ["audio"]

CONF_ENABLED = "enabled"
CONF_EQUALIZER = "equalizer"
CONF_LIMITER = "limiter"
CONF_Q = "q"
CONF_RELEASE = "release"

MAX_FILTERS = 4
MAX_GAIN = 24
DEFAULT_RELEASE = "150ms"
COEFFICIENT_ONE = 1 << 29

DspSpeaker = speaker_dsp_ns.class_("DspSpeaker", cg.Component, speaker.Speaker)


def _set_stream_limits(config: ConfigType) -> ConfigType:
    audio.set_stream_limits(
        min_bits_per_sample=16,
        max_bits_per_sample=32,
        max_channels=2,
    )(config)
    return config


def _validate_audio_compatibility(config: ConfigType) -> None:
    audio.final_validate_audio_schema(
        "speaker_dsp",
        audio_device=CONF_OUTPUT_SPEAKER,
        bits_per_sample=config[CONF_BITS_PER_SAMPLE],
        channels=config[CONF_NUM_CHANNELS],
        sample_rate=config[CONF_SAMPLE_RATE],
    )(config)


def _validate_filter_frequencies(config: ConfigType) -> ConfigType:
    # A filter at or above half the sample rate is not stable
    limit = config[CONF_SAMPLE_RATE] / 2
    for index, conf in enumerate(config.get(CONF_EQUALIZER, {}).get(CONF_FILTERS, [])):
        if conf[CONF_FREQUENCY] >= limit:
            raise cv.Invalid(
                f"The frequency must be below half the sample rate ({limit:.0f} Hz)",
                path=[CONF_EQUALIZER, CONF_FILTERS, index, CONF_FREQUENCY],
            )
    return config


def _peaking_filter(
    sample_rate: int, frequency: float, gain: float, q: float
) -> list[int]:
    """Coefficients gain, a1, a2 of a peaking equalizer (Audio EQ Cookbook) in Q29.

    The numerator of the cookbook filter is its denominator plus gain (1 - z^-2).
    """
    amplitude = 10 ** (gain / 40)
    omega = 2 * math.pi * frequency / sample_rate
    alpha = math.sin(omega) / (2 * q)
    a0 = 1 + alpha / amplitude
    coefficients = (
        alpha * (amplitude - 1 / amplitude) / a0,
        -2 * math.cos(omega) / a0,
        (1 - alpha / amplitude) / a0,
    )
    return [round(value * COEFFICIENT_ONE) for value in coefficients]


CONFIG_SCHEMA = cv.All(
    speaker.SPEAKER_SCHEMA.extend(
        {
            cv.GenerateID(): cv.declare_id(DspSpeaker),
            cv.Required(CONF_OUTPUT_SPEAKER): cv.use_id(speaker.Speaker),
            # The format that this speaker gets and passes on. A speaker that plays to this one reads it in its
            # own validation, so it cannot come from the output speaker.
            cv.Required(CONF_BITS_PER_SAMPLE): cv.one_of(16, 32, int=True),
            cv.Required(CONF_NUM_CHANNELS): cv.int_range(min=1, max=2),
            cv.Required(CONF_SAMPLE_RATE): cv.int_range(min=8000, max=48000),
            # Makes the audio louder. The limiter then also keeps the peaks at full scale, with or without the
            # limiter option.
            cv.Optional(CONF_GAIN): cv.templatable(
                cv.All(cv.decibel, cv.float_range(min=0, max=MAX_GAIN))
            ),
            # Keeps the peaks below the level where the gain of the DAC clips them
            cv.Optional(CONF_LIMITER): cv.Schema(
                {
                    cv.Required(CONF_AUDIO_DAC): cv.use_id(audio_dac.AudioDac),
                    cv.Optional(CONF_ENABLED): cv.templatable(cv.boolean),
                    cv.Optional(
                        CONF_RELEASE, default=DEFAULT_RELEASE
                    ): cv.positive_time_period_milliseconds,
                }
            ),
            cv.Optional(CONF_EQUALIZER): cv.Schema(
                {
                    cv.Optional(CONF_ENABLED): cv.templatable(cv.boolean),
                    cv.Required(CONF_FILTERS): cv.All(
                        cv.ensure_list(
                            {
                                cv.Required(CONF_FREQUENCY): cv.All(
                                    cv.frequency, cv.float_range(min=20, max=20000)
                                ),
                                cv.Required(CONF_GAIN): cv.All(
                                    cv.decibel, cv.float_range(min=-24, max=12)
                                ),
                                cv.Optional(CONF_Q, default=1.0): cv.float_range(
                                    min=0.3, max=10
                                ),
                            }
                        ),
                        cv.Length(min=1, max=MAX_FILTERS),
                    ),
                }
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
    _validate_filter_frequencies,
    _set_stream_limits,
)

FINAL_VALIDATE_SCHEMA = _validate_audio_compatibility


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await speaker.register_speaker(var, config)

    output_speaker = await cg.get_variable(config[CONF_OUTPUT_SPEAKER])
    cg.add(var.set_output_speaker(output_speaker))

    sample_rate = config[CONF_SAMPLE_RATE]

    limiter = config.get(CONF_LIMITER)
    gain = config.get(CONF_GAIN)

    if limiter or gain is not None:
        release = (
            limiter[CONF_RELEASE]
            if limiter
            else cv.positive_time_period_milliseconds(DEFAULT_RELEASE)
        )
        release_frames = release.total_milliseconds * sample_rate / 1000
        step = 1 - math.exp(-1 / release_frames) if release_frames > 0 else 1
        cg.add(
            var.set_limiter_release_step(min(round(step * (1 << 32)), (1 << 32) - 1))
        )

    if limiter:
        dac = await cg.get_variable(limiter[CONF_AUDIO_DAC])
        cg.add(var.set_limiter_audio_dac(dac))
        if (enabled := limiter.get(CONF_ENABLED)) is not None:
            enabled = await cg.templatable(enabled, [], bool)
            cg.add(var.set_limiter_enabled(enabled))

    if gain is not None:
        gain = await cg.templatable(gain, [], float)
        cg.add(var.set_gain(gain))

    if equalizer := config.get(CONF_EQUALIZER):
        cg.add(var.set_equalizer_sample_rate(sample_rate))
        for conf in equalizer[CONF_FILTERS]:
            cg.add(
                var.add_equalizer_filter(
                    *_peaking_filter(
                        sample_rate, conf[CONF_FREQUENCY], conf[CONF_GAIN], conf[CONF_Q]
                    )
                )
            )
        if (enabled := equalizer.get(CONF_ENABLED)) is not None:
            enabled = await cg.templatable(enabled, [], bool)
            cg.add(var.set_equalizer_enabled(enabled))
