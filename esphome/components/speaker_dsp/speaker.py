import math

import esphome.codegen as cg
from esphome.components import audio, audio_dac, speaker
import esphome.config_validation as cv
from esphome.const import (
    CONF_AUDIO_DAC,
    CONF_BITS_PER_SAMPLE,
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
CONF_LIMITER = "limiter"
CONF_RELEASE = "release"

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
            # Keeps the peaks below the level where the gain of the DAC clips them
            cv.Required(CONF_LIMITER): cv.Schema(
                {
                    cv.Required(CONF_AUDIO_DAC): cv.use_id(audio_dac.AudioDac),
                    cv.Optional(CONF_ENABLED): cv.templatable(cv.boolean),
                    cv.Optional(
                        CONF_RELEASE, default="150ms"
                    ): cv.positive_time_period_milliseconds,
                }
            ),
        }
    ).extend(cv.COMPONENT_SCHEMA),
    cv.only_on([PLATFORM_ESP32]),
    _set_stream_limits,
)

FINAL_VALIDATE_SCHEMA = _validate_audio_compatibility


async def to_code(config: ConfigType) -> None:
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await speaker.register_speaker(var, config)

    output_speaker = await cg.get_variable(config[CONF_OUTPUT_SPEAKER])
    cg.add(var.set_output_speaker(output_speaker))

    limiter = config[CONF_LIMITER]
    dac = await cg.get_variable(limiter[CONF_AUDIO_DAC])
    cg.add(var.set_limiter_audio_dac(dac))
    release_frames = (
        limiter[CONF_RELEASE].total_milliseconds * config[CONF_SAMPLE_RATE] / 1000
    )
    step = 1 - math.exp(-1 / release_frames) if release_frames > 0 else 1
    cg.add(var.set_limiter_release_step(min(round(step * (1 << 32)), (1 << 32) - 1)))
    if (enabled := limiter.get(CONF_ENABLED)) is not None:
        enabled = await cg.templatable(enabled, [], bool)
        cg.add(var.set_limiter_enabled(enabled))
