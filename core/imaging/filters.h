// Per-pixel stages of the page pipeline, fused so a 12 MP page is walked once
// per group instead of once per slider. Pure buffer math.
#pragma once

#include <array>
#include <cstdint>
#include <stop_token>

#include "imaging/shadow.h"
#include "render/engine.h"

namespace jocasta {

// Brightness, contrast and gamma collapse into one 256-entry table, applied in
// that order: the same result the three separate stages produced.
std::array<uint8_t, 256> tone_table(float brightness, float contrast, float gamma);

// Shadow gain and auto-levels in one write pass. The levels range is measured
// on the gain-corrected luma first, so the result matches flattening the page
// and then stretching it. `levels_strength` 0 turns the stretch off.
void apply_shadow_levels(Bitmap& bitmap, const ShadowGainSampler& gain, float strength, float whiten,
                         float levels_strength, std::stop_token stop = {});

// One pass for the tone table.
void apply_tone(Bitmap& bitmap, const std::array<uint8_t, 256>& table, std::stop_token stop = {});

}  // namespace jocasta
