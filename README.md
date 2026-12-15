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

## Non-negotiable requirement: background operation

Preserve SDR++Brown's Android background-operation behavior as a core requirement. Selected SDRIAK changes must not replace or regress Brown's Android lifecycle, receiver runtime, audio handling, or process behavior.

Before changing Android lifecycle or power-management code, document and test the current Brown behavior separately for:
- App moved to the background while SDR reception is active.
- Device screen turned off while SDR reception is active.
- Returning to the app after its window is recreated.
- Audio output and SDR reception continuity during each transition.

Do not introduce SDRIAK lifecycle or sleep-management behavior as part of unrelated UI ports. Any future lifecycle change must preserve Brown's working behavior and be validated on the target Android device.

## First milestone: touch-friendly menu panel

Add Android single-finger drag-to-scroll for the menu: the user can swipe vertically from anywhere in the menu content, without needing to grab the scrollbar. Preserve taps, buttons, sliders, menu reorder/long-press interactions, waterfall gestures, and desktop mouse behavior. Port and adapt SDRIAK's touch-scroll recognizer rather than implementing a separate panel-movement gesture.

## Build profile

The initial Lite profile should retain:
- RTL-SDR source
- RTL-TCP source
- SDR++ Server source/client support where applicable
- Core AM/FM/SSB demodulation
- Audio output
- Recorder and frequency manager (to be evaluated for target device)

Other hardware backends and specialized decoders should be optional and excluded from the default Android TV build unless required.

## Repository branch workflow

- `master`: stable, tested baseline.
- `feature/*`: isolated implementation work.
- Do not commit experimental changes directly to `master`.
- Keep upstream Brown and SDRIAK integration commits attributable and reviewable.
- Do not remove code or dependencies until the Android build profile is verified.

## License and attribution

This project is derived from SDR++Brown and may incorporate selected changes from SDRIAK. See the upstream repositories and the license files in this repository for attribution and redistribution terms:
- https://github.com/sannysanoff/SDRPlusPlusBrown
- https://github.com/bubnikv/sdriak

Do not remove upstream copyright or license notices.
