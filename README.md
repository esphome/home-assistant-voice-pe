# Home Assistant Voice: Preview Edition

This is the ESPHome source code of the [Home Assistant Voice: Preview Edition](https://www.home-assistant.io/voice-pe/).

See [the documentation](https://voice-pe.home-assistant.io/) for set up and troubleshooting.

If you need to re-install the firmware, [use this installer](https://esphome.github.io/home-assistant-voice-pe/).

## LED status legend

The read-only **LED status** sensor on the device page in Home Assistant reports the firmware's selected ring indication. It is separate from the **LED Ring** light, which controls the user color and brightness. Several animations use that color, so the same indication can look different on different devices.

| LED status | What the ring is showing |
| --- | --- |
| `idle` | No status animation; the ring shows the user's light setting or is dark. |
| `waiting_for_command` | Slow clockwise spin after the wake word. |
| `listening` | Fast clockwise spin while capturing the command. |
| `thinking` | Two pulsing lights while processing the command. |
| `replying` | Fast counterclockwise spin while responding. |
| `error` | Fast red pulse for a voice assistant error. |
| `muted_or_silent` | Red markers by the microphones when muted or by the speaker when audio is muted or at zero volume. |
| `timer_ticking` | A portion of the ring shows the remaining time. |
| `timer_ringing` | The ring blinks when a timer expires. |
| `booting` | Solid warm white before Wi-Fi connects; light-blue twinkle once connected. |
| `improv_ble` | Warm-white twinkle during Bluetooth setup. |
| `no_ha_connection`, `not_ready` | Red twinkle when disconnected or when the assistant is not ready. |
| `voice_kit_startup_failed` | A static red X when the audio hardware fails to start. |
| `center_button`, `volume_display` | The ring lights up for a button press or shows the current volume. |
| `jack_plugged`, `jack_unplugged` | A ripple when the audio jack is connected or disconnected. |
| `factory_reset_warning`, `factory_reset_confirmed` | A reset warning animation or solid red once the reset is confirmed. |
| `easter_egg` | A red ring that clears segment by segment, followed by a rainbow. |
| `off` | The firmware explicitly turned off the status lights during a button sequence. |

Home Assistant cannot receive live sensor updates while the device is disconnected. In that case, use the physical ring and this legend.

## Promote a pre-release to stable

Edit the release on GitHub. Update the description with the changes since the last stable release. Home Assistant shows this description in the firmware update dialog. If the description is blank, the dialog keeps the original notes.

Clear **Set as a pre-release**, select **Set as the latest release**, and save. Approve the production deployment in [Update latest build](https://github.com/esphome/home-assistant-voice-pe/actions/workflows/update-latest.yml). This publishes the tested firmware for both device variants without rebuilding it.

If no deployment appears, select **Run workflow** on the same page. Choose `dev`, enter the release tag, and approve the production deployment.
