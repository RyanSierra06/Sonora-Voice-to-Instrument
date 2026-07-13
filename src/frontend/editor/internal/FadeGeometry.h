#pragma once

// Fade-editor handle/dot geometry constants shared by WaveformComponent and the
// MainComponent overlays (extracted verbatim from MainComponent.cpp).

// Fade handle dot geometry — shared by drawFade + the hit-test so they always agree.
static constexpr float kFadeHandleTopPx = 10.0f;  // apex/dot sits this far below the top so the FULL dot shows
static constexpr float kFadeHandleR     = 8.0f;   // dot radius; active a bit larger — big, easy to grab
static constexpr float kFadeGrabRadius  = 30.0f;  // generous grab distance
static constexpr float kFadeEdgePad     = 6.0f;   // pull rest/corner dots off the side edges so they clear the corner

// A fade's MID (curve) dot needs at least this much on-screen width to be shown/grabbed — below it
// there's no room to drag a curve and it would just overlap the length dot on a tiny clip.
static constexpr float kFadeMidMinWidth = 5.0f * kFadeHandleR;   // ~40px (hide the mid dot on very narrow fades)
