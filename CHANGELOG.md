# Changelog

All notable changes to EDOSpread12. Versions follow the git tags; the format is
[Keep a Changelog](https://keepachangelog.com/).

## [Unreleased]

## [0.9.6] - 2027-01-01

### Added

- **MPE pass-through** (off at first): notes that are MPE already, with their bends, pressure and
  timbre, go through unchanged. Notes on channel 1 are still spread.

### Changed

- The editor's MPE output group is now **MPE**, with Output and Pass-through.
- The editor's "Fill all keys" button is now **Reset keys**. It does the same: every key back to the
  step the EDO and Fill give, over hand edits.
- The editor's EDO knob is flat: a solid cap with a pointer, and a ring that shows the value. It turns
  in whole steps, and a click of the wheel is one EDO.
- The shared editor code (uw-ui) is updated to the version the other products use. It changes nothing
  else in this editor.

## [0.9.5] - 2026-12-24

No changes; released with the other products at 0.9.5.

## [0.9.4] - 2026-12-24

### Added

- **MPE output** (off at first): each note goes out on a channel of its own, bent to its exact step, up
  to 15 at once, so the steps are heard where only MIDI 1.0 reaches the synth, as in REAPER. The
  synth's MPE needs to be on too, with a bend range of 48.
- The editor's header shows the version; a build off a release's tag adds its commit.

### Known gaps

- MPE output reads its input as an ordinary keyboard's. An MPE controller's per-note bends, pressure
  and timbre move every note, so turn the sender's own MPE off (KeyboardEDO's too).

## [0.9.3] - 2026-12-19

No changes; released with the other products at 0.9.3.

## [0.9.2] - 2026-12-08

No changes; released with the other products at 0.9.2.

## [0.9.1] - 2026-11-26

### Added

- An AUv2 MIDI effect on the Mac, for Logic's MIDI FX slot. Built with Unlikelyware's fork of
  clap-wrapper, it sends MIDI 2.0 with each note's exact pitch, so in Logic the synth after it
  plays the EDO's steps. REAPER doesn't pass notes through an AU MIDI effect; use the CLAP there.

### Changed

- Help opens the help page in a window of the plugin's own, not in the web browser. Nothing is
  written to the temp folder, and on Linux no web server runs in the host any more.

## [0.9.0] - 2026-11-14

First public preview.

### Added

- MIDI note effect that plays any EDO from 1 to 96 from an ordinary 12-key keyboard, each key on the
  step you give it.
- Exact pitch as a MIDI 2.0 Pitch 7.9 attribute, or in the CLAP note dialect for hosts such as
  Bitwig.
- An editor for the key map, and no stuck notes when the map changes while notes sound.
- CLAP plugin for Linux (x86-64) and macOS 26 or later (Apple Silicon).
