#pragma once
// fnc-nx (2026-11-30, the fights' missing crowd): LOAD_ALU_CONSTANT data the engine fills after the draw.
//
// D3D's sub_82CE5B48 writes a LOAD_ALU_CONSTANT packet: the GPU reads the constants from the data's address when it
// runs the packet, after the frame is submitted. Renut copies them at the draw (d3d/hooks/draw.cpp,
// FncMirrorOwnedConstants). FNC's crowd fills its per-spectator constants (vertex c40-c191, one float4 a spectator)
// after issuing the draw and before the frame's Swap (also skinning palettes, c40-c191, measured with
// fnc_diag_late_constants). Off by default (fnc_late_constants): the crowd's missing stands turned out to be the draw
// range limit (render/draw.cpp MaxDrawVertexRange) and the texel rounding of unnormalized fetches (XenosRecomp
// shader_common.h texelToUV*), and with those fixed the crowd draws right without it; on, the render thread waits for
// the game's Swap at those draws.
//
// fnc_render_palettes handles the known physical vertex c40-c191 range directly at draw execution, after queued
// async resource waits. It uses UINT64_MAX for swaps to avoid a frame-wide wait. With fnc_late_constants enabled,
// the loads whose data changes between their draw and the frame's Swap are learned at the Swap (by their register
// range). A draw that applies such a load carries it in its capture; before the render thread draws it, it waits until
// the game has passed that frame's Swap and copies the data from guest memory into its device, as the GPU would.
#include <cstdint>
#include <vector>

#include <rex/types.h>

namespace renut::gpu::fnc_late {

struct LateLoad {
  u32 data = 0, start = 0, count = 0;
  bool pixel = false;
};

#if RENUT_GAME_FNC
// Game thread, at a draw's capture: the learned-late loads the draw applies (moved out), and the Swaps passed so far.
void TakeForDraw(std::vector<LateLoad> &out, uint64_t &swaps);
// Render thread: unless swaps is UINT64_MAX, wait (bounded) for Swap number swaps + 1, then copy each load into
// 'device' (a device snapshot's bytes) and marks its constant groups in the dirty masks (m_Pending's bit order).
void Apply(const std::vector<LateLoad> &loads, uint64_t swaps, u8 *device, uint64_t *vs_dirty, uint64_t *ps_dirty);
#endif

}  // namespace renut::gpu::fnc_late
