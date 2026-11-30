/**
 * sa2-nx (2026-10-20): a function the input system calls at every controller state read (InputSystem::GetState),
 * before the read: Renut's late input delays the frame's first read there and its latency probe notes the read
 * (rex::latency::BeforeInputRead / NoteInputRead, app/src/renut_engine/sa2_compat/frame_latency.cpp; banjo-nx calls
 * them from its SDK directly). None by default.
 */
#pragma once

#include <cstdint>

namespace rex::input {

using ReadHook = void (*)();
void SetReadHook(ReadHook hook);

// fnc-nx (2026-12-01): a function the input system calls after every successful controller state read of a user,
// which may change the state the game sees (FNC's mod menu: hold Back to open, a neutral pad while it is open). None
// by default.
struct X_INPUT_STATE;
using StateFilter = void (*)(uint32_t user_index, X_INPUT_STATE* state);
void SetStateFilter(StateFilter filter);

}  // namespace rex::input
