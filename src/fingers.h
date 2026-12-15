// fingers.h - the fingers of your rider's left glove, for the goggles' tear-off.
//
// The game's rider has no bones past the forearm: the glove is one stiff piece, shut round the grip. But its
// fingers are modelled, each on its own, and every gear has the same glove (hand_shape.h: 297 points, in four
// poses). So: the gear's points are told apart by the nearest of those - which finger, and how far it goes with
// each of the finger's three joints - and the game's own vertex shader bends them, at rest, before the forearm
// carries them (proc_hooks: kFingerVertexApply, the same sums as Bend here).
#pragma once
#include "hand_shape.h"
#include <vector>

namespace mxcam {
namespace fingers {

constexpr int kFingers = 5;

struct Rig {                             // in the gear's own space, at rest
    float joint[kFingers * 3][3] = {};   // each finger's knuckle, middle joint and last joint
    float axis[kFingers][3] = {};        // turned round this (to the right hand's rule), it straightens
};
struct Angles { float degrees[kFingers][3] = {}; };  // each joint straightened this far from how it's modelled

// Which of the four poses the glove among these points (x, y, z each) is in, or -1: no left glove there. elbow:
// the left forearm's bone at rest; scale: the rest pose's units a foot. table: for each point its finger (-1:
// none) and its share of each joint's turn.
int Match(const std::vector<float>& points, const float elbow[3], double scale, std::vector<float>& table);
Rig RigOf(int shape, const float elbow[3], double scale);

// The tear-off's hand at t seconds (tricks::Tear): off the bar it opens, pinches the tab, springs open as the film
// goes, and shuts round the grip again as it comes down on it (back: when it's there). share: 0 not at all .. 1.
Angles Tear(int shape, double t, double back, double share);

// Where the thumb and the index finger meet on the tab, from the elbow, at rest, in feet.
void Pinch(int shape, double out[3]);

// One point bent as the shader does it (n: its normal, or null).
void Bend(const Rig& rig, const Angles& a, const float texel[4], float p[3], float* n);

}  // namespace fingers
}  // namespace mxcam
