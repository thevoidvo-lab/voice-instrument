# Voice Instrument

Play piano, guitar or drums **into a Discord voice call** on [Valenced](https://valenced.app). Everyone in the call hears you play — and the sound can be shaped to feel like it's played in a real room, at a distance, through a microphone.

## Install

Grab the zip from the latest release (Actions → Artifacts, or Releases) and install it in Valenced.

## Features

- **Three instruments**: piano (additive partials), guitar (Karplus-Strong plucked string), drums (kick, snare, clap, hi-hat, open hat, tom, crash).
- **Plays into the call**: your notes are mixed into the mic stream through the OpenSL ES recorder hook, so it sounds like you're really playing. Works with headphones too.
- **Real-life shaping**:
  - **Distance 0-100%** — far away sounds quieter, muffled, and reverberant.
  - **Room 0-100%** — Schroeder reverb amount (small room → big hall).
  - **Microphone 0-100%** — band-limited mic path with light compression, soft saturation, and a whisper of noise floor.
  - **Volume 0-150%** — instrument level in the call.
  - **Hear yourself** — plays your instrument in headphones (needs headphones to avoid echo).
- **Call bar button**: a piano-keys button appears next to Soundboard in the call controls; it opens the instrument sheet with a playable keyboard/pads, octave shift, and the sliders above.

## How it works

Discord Android records the mic in C++ through OpenSL ES. `libvoiceinstrument.so` patches the OpenSL ES function tables so that, for audio **recorders only**, each filled mic buffer passes through our mix right before Discord reads it. The synth and space/mic model are pure C and run on the phone — no network, no audio assets.

- `native/synth.h` — piano / guitar / drums synthesis.
- `native/fx.h` — distance (low-pass, high-pass, gain), room reverb, mic band-pass + compression + saturation.
- `native/voiceinstrument.c` — OpenSL ES hook, JNI bridge, mix ring. The OpenSL vtable-patching technique is adapted from jaxman's [Voice Changer](https://github.com/sugar-stained/valenced-voice-changer) (GPL-3.0).
- `src/main/kotlin/app/voidvo/voiceinstrument/` — plugin entry, render loop, monitor, settings.
- `js/index.ts` — the Discord-component sheet and the call-bar button.

## License

GPL-3.0. See [LICENSE](LICENSE).
