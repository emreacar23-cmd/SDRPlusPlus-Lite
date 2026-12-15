# Demodulation Profile Manager

## Purpose

Provide consistent, predictable demodulation presets for mobile and desktop while keeping the SDR++Brown DSP chain and Android lifecycle unchanged.

This is an additive control/configuration layer. It must not replace demodulators, alter receiver threading, change Android lifecycle handling, or affect background reception.

## Source-code baseline (feature/demodulation-profiles)

The radio module already switches demodulators and restores settings stored under the selected radio instance and demodulator name.

Relevant implementation:
- `decoder_modules/radio/src/radio_module.h`
  - `instantiateDemod()` creates a demodulator using its declared default bandwidth.
  - `selectDemod()` loads the selected demodulator's saved settings, configures VFO limits/reference/sample rate, applies bandwidth, squelch, noise blanker and deemphasis, then starts the demodulator.
  - `setBandwidth()` clamps the value to the active demodulator limits, updates the VFO and DSP demodulator, and persists the value for that demodulator.
- `decoder_modules/radio/src/demod.h` exposes per-demodulator default/minimum/maximum bandwidth and capability flags.
- `decoder_modules/radio/src/radio_module_interface.h` defines the built-in mode IDs.
- `misc_modules/frequency_manager/src/frequency_manager.h` already defines bookmarks with frequency, bandwidth and demodulator mode. This should be reused for saved channel/frequency behavior rather than creating a competing bookmark store.

## Existing default bandwidths

Values below are read from the demodulator implementations and are in Hz.

| Mode | Default | Minimum | Notes |
|---|---:|---:|---|
| NFM | 12,500 | 1,000 | FM demodulator |
| WFM | 150,000 | 50,000 | Broadcast FM; stereo and RDS capabilities |
| AM | 10,000 | 1,000 | AM demodulator |
| DSB | 4,600 | 1,000 | DSB demodulator |
| USB | 2,800 | 500 | SSB upper sideband |
| LSB | 2,800 | 500 | SSB lower sideband |
| CW | 200 | 50 | CW demodulator |
| RAW | Audio sample rate | Audio sample rate | Bandwidth is locked to sample rate |

The declared maximum bandwidth is demodulator-specific and must be queried at runtime. Do not duplicate or hardcode those limits in the profile manager.

## Target behavior

### Profile resolution order

When a user selects a demodulator or recalls a channel:

1. If a channel/frequency bookmark has an explicit mode and bandwidth, apply those values.
2. Otherwise, restore the user's saved settings for the selected demodulator.
3. If no saved value exists, use the demodulator's declared defaults.
4. Clamp bandwidth to the active demodulator's runtime minimum and maximum.
5. Apply through the existing radio module/VFO APIs so the UI, VFO and DSP stay synchronized.

### Manual override

- Manual bandwidth changes must remain supported.
- A manual change made while recalling a saved channel belongs to that channel/bookmark.
- A manual change without an active saved channel updates the existing per-demodulator setting.
- An explicit Auto Profile setting controls whether mode changes use profile defaults or restore the last manual value. The UI must make the active behavior visible.
- Do not silently overwrite a user's saved channel settings when changing a global default.

### Mode-aware secondary settings

Only apply settings supported by the active demodulator:
- WFM: stereo, RDS and deemphasis.
- NFM/WFM: FM-specific IF noise reduction where supported.
- AM/USB/LSB/CW: their existing demodulator-specific AGC controls.
- Squelch and noise blanker: use existing radio-module controls and capability flags.

Do not force a generic AGC, stereo or deemphasis value onto modes that do not support it. Keep existing DSP configuration methods as the source of truth.

## Bookmark profile storage (implemented on feature/demodulation-profiles)

The Frequency Manager now carries an optional JSON object named `profile` on each `FrequencyBookmark`.

- Legacy bookmarks without `profile` load as an empty object and remain valid.
- The profile is preserved when loading/saving lists, editing a bookmark, importing/exporting bookmark JSON, and refreshing waterfall bookmark entries.
- `get_bookmarks` includes the `profile` object in each returned bookmark.
- Debug command `set_bookmark_profile` accepts `bookmark_name|profile_json`; the JSON value must be an object. Example:

```text
set_bookmark_profile|Local FM|{"schema_version":1,"squelch":{"enabled":true,"level_db":-65},"demod":{"stereo":true,"rds":true}}
```

The profile object is stored as JSON and unknown keys are preserved. The applied profile fields are:
- `squelch.enabled` (boolean)
- `squelch.level_db` (number; the existing radio setter clamps this to the supported range)
- `demod.low_pass` and `demod.high_pass` (NFM)
- `demod.stereo`, `demod.low_pass`, `demod.rds`, `demod.rds_info`, `demod.rds_incremental` (WFM)
- `demod.agc_attack_ms`, `demod.agc_decay_ms`, `demod.carrier_agc` (AM)

Mode-specific fields are sent through a typed Radio Interface command to the active demodulator. Each demodulator ignores keys it does not support; numeric AM AGC values are clamped to the same ranges used by its controls.

When a bookmark is recalled, the selected mode is applied first, then the bookmark bandwidth, then squelch and mode-specific profile fields. Missing fields do not overwrite current settings. Legacy bookmarks with no profile therefore behave as before.

NFM IF noise reduction, noise blanker, deemphasis and settings belonging to other demodulators are not yet part of the applied bookmark-profile schema.

## Verification checklist before release

Static/source-level checks:
- [ ] Legacy bookmark JSON without `profile` still loads.
- [ ] A profile object survives list save/load and bookmark JSON import/export.
- [ ] A non-object or malformed profile is rejected or normalized safely.
- [ ] Bookmark recall applies mode before bandwidth and applies only valid squelch fields.
- [ ] Squelch level is clamped by the existing radio module setter.
- [ ] Profile recall does not change Android lifecycle, receiver threads, or audio routing.

Target-device checks (X96 Max Plus Q2, Android 9, ARMv7):
- [ ] Switch NFM → AM → WFM and confirm each mode restores its own bandwidth.
- [ ] Confirm default bandwidths are used when no per-mode override exists.
- [ ] Set a manual bandwidth in each mode, switch away and back, and confirm that mode's saved value returns.
- [ ] Recall a channel with squelch enabled/level set; confirm audio gate behavior.
- [ ] Recall a legacy channel without a profile; confirm no regression.
- [ ] Repeat with SDR reception active, then background the app and turn the screen off; verify receiver/audio continuity separately.

No build or device test is considered passed until its actual result is recorded. The branch currently has no GitHub Actions run for the latest commits.

## Implementation sequence

1. Preserve this source-code baseline and add tests around profile selection/resolution without changing the DSP or Android lifecycle.
2. Introduce a small profile resolver that consumes the active demodulator's declared defaults and limits; it must not own or reimplement DSP state.
3. Integrate channel bookmark recall with the existing FrequencyManager data model.
4. Add Auto Profile and manual-override controls to the mobile-first UI; keep desktop controls functional.
5. Validate mode switching, saved settings, frequency bookmarks, sample-rate changes, and Android background reception on the target device.

## Non-goals and safety constraints

- No Android lifecycle, foreground/background, receiver-thread, audio-thread or power-management changes.
- No replacement of SDR++Brown's demodulator implementations.
- No second independent channel/favorites database.
- No hardcoded bandwidth limits where the demodulator already exposes runtime limits.
- No claim of runtime/build verification until an Android ARMv7 build and target-device tests have passed.
