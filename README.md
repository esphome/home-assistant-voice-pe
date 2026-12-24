# Home Assistant Voice: Preview Edition

This is the ESPHome source code of the [Home Assistant Voice: Preview Edition](https://www.home-assistant.io/voice-pe/).

See [the documentation](https://voice-pe.home-assistant.io/) for set up and troubleshooting.

If you need to re-install the firmware, [use this installer](https://esphome.github.io/home-assistant-voice-pe/).

## Promote a pre-release to stable

Edit the release on GitHub. Update the description with the changes since the last stable release. Home Assistant shows this description in the firmware update dialog. If the description is blank, the dialog keeps the original notes.

Clear **Set as a pre-release**, select **Set as the latest release**, and save. Open [Update latest build](https://github.com/esphome/home-assistant-voice-pe/actions/workflows/update-latest.yml).

Older tags such as `26.12.0` run a workflow that keeps the original notes. To publish revised notes for these tags, cancel the automatic run. Select **Run workflow**, choose `dev`, and enter the release tag. You can also run the workflow manually if no deployment appears.

Approve the production deployment for the selected run. This publishes the tested firmware for both device variants without rebuilding it.
