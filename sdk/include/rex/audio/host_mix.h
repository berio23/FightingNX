#pragma once
// fnc-nx (2026-12-11): sound of the host app's own (FightingNX's studio intro, app/src/fnc/fnc_intro.cpp) mixed into
// the output. The output thread calls the function once per buffer, after the game's voices are mixed and before
// the conversion to 16-bit: interleaved stereo float, 48 kHz, `frames` sample pairs. The function may change the
// game's mix too (duck it). Today the Switch output calls it (switch_audio_system.cpp FillBuffer); the Switch
// output starts when the game creates its first voice or StartHostMixOutput is called; HostMixActive says whether
// it is running yet.
#include <cstdint>

namespace rex::audio {

using HostMixFn = void (*)(float* stereo, uint32_t frames);

// Any thread; nullptr removes it. The output thread reads it at every buffer.
void SetHostMix(HostMixFn fn);
HostMixFn GetHostMix();

// Set by an output that calls the host mix, once it runs.
void NoteHostMixOutputRunning();
bool HostMixActive();

// Opens the output now, before the game's first voice does (the Switch's only plays once a voice exists). False
// when no output that mixes the host's sound is there (yet). The audio system registers the starter.
bool StartHostMixOutput();
void SetHostMixStarter(bool (*starter)());

}  // namespace rex::audio
