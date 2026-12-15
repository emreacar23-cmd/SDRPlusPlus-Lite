# SDR++ Lite

A lightweight, touch-first SDR++-based receiver focused on Android TV boxes and ARM devices.

## Project goals

- Preserve the proven SDR++ signal-processing core.
- Prioritize RTL-SDR / RTL-TCP and practical receiver workflows.
- Improve touch interaction for phones and Android TV devices.
- Keep the runtime and build footprint small by making optional modules configurable.
- Avoid disrupting existing SDR++ Server and RTL-TCP installations.

## Initial target hardware

- X96 Max Plus Q2 (Android 9, ARM)
- Nooelec NESDR Smart v5 (RTL2832U/R820T2 family)

## Development principles

1. Keep upstream-derived code recognizable and maintain a clear change history.
2. Port individual SDRIAK improvements only after inspecting their behavior and dependencies.
3. Do not delete modules merely to reduce the source tree; disable unnecessary modules through build options first.
4. Keep experimental changes on feature branches and merge only after build and device tests.
5. Record upstream origins and preserve all applicable copyright and license notices.

## First milestone: touch-friendly menu panel

Add a gesture that moves the entire menu panel vertically by dragging a dedicated handle/header area. This is distinct from scrolling the menu's contents. Existing taps, menu controls, waterfall gestures, and desktop pointer behavior must remain intact.

## Build profile

The initial Lite profile should retain:
- RTL-SDR source
- RTL-TCP source
- SDR++ Server source/client support where applicable
- Core AM/FM/SSB demodulation
- Audio output
- Recorder and frequency manager (to be evaluated for target device)

Other hardware backends and specialized decoders should be optional and excluded from the default Android TV build unless required.

## License and attribution

This project is derived from SDR++Brown and may incorporate selected changes from SDRIAK. See the upstream repositories and the license files in this repository for attribution and redistribution terms:
- https://github.com/sannysanoff/SDRPlusPlusBrown
- https://github.com/bubnikv/sdriak

Do not remove upstream copyright or license notices.
