// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

/* The pet's and the kiss's planners and pose makers (port_pet.cpp), for port_kiss.cpp. */

#pragma once

namespace Native::Port {

/// What the pat is for one villager: how deep it bows; where the player's palm rests (how far round the head from
/// straight above, how high above the ground, how far ahead of the player); how far the player walks closer first;
/// how far it hops back first (the bow comes that close).
struct PetPlan {
    float s, phi, H, Z, walk, back;
};
/// geo: the villager's joints: base (in its own space: it faces +z, the ground at 0), chest from base, head from
/// chest, feel from head (each in its parent bone's frame), then the skull's radius: 13 numbers. D: how far its root
/// is from the player.
PetPlan PetPlanFor(const float* geo, float D);
/// The skull's radius for a species' model code ("der00": the first three letters count).
float PetSkull(const char* code);
/// A cat's joints, for a villager that cannot be measured (13 numbers, as PetPlanFor takes).
const float* PetAnyGeo();
/// The player's pat made into "vins_pet_live" (left: the left hand does it). -> its animation index, or -1.
int PetMakePlayer(float H, float Z, float phi, float back, int left);
/// The villager's bow of depth s made into "vins_petted_live". -> its animation index, or -1.
int PetMakeVillager(float s);

/// What the kiss is for one villager: how far the kiss's line tilts (up toward the player: positive); how far the
/// player leans in, the villager; where the two faces meet (how high above the villager's ground, how far ahead of its
/// root); how far the player walks closer first; how far it hops back first (the villager's face comes that close).
struct KissPlan {
    float g, lp, lv, H, zv, walk, back;
};
/// geo: the villager's joints as PetPlanFor takes them (12 numbers are read). face: its kiss point (KissFace).
/// D: how far its root is from the player.
KissPlan KissPlanFor(const float* geo, const float* face, float D);
/// A species' build by its model's code: its joints as modelled, 12 numbers as PetPlanFor / KissPlanFor take them
/// (base from the root; chest, head, feel each from its parent), or nullptr for a code that is not a villager's.
const float* SpeciesGeo(const char* code);
/// The kiss point of a species (the front of its snout / beak / trunk), from the head's middle, head level: up, ahead.
const float* KissFace(const char* code);
/// How far a villager with this face tilts its head in the kiss.
float KissRoll(const float* face);
/// The player's kiss made into "vins_kiss_live": its kiss point H high and Z ahead of where it stands, on the line g,
/// leaning lp. -> its animation index, or -1.
int KissMakePlayer(float H, float Z, float g, float lp, float back);
/// The villager's made into "vins_kissed_live". -> its animation index, or -1.
int KissMakeVillager(float g, float lv, float roll);
/// How much of the way back to where it stood the player has gone at this frame of its kiss (0 .. 1): it goes back
/// in the two hops at the end.
float KissRetreat(float frame);
/// The kiss's length in frames; the frames at which the player's eyes shut and open.
int KissFrames();
int KissEyesShut();
int KissEyesOpen();

/// The hug: a species' row in the hug's tables by its model's code (a cat's for a code the table has not); whether the
/// code is one of the table's.
int HugSpecies(const char* code);
int HugKnown(const char* code);
/// Where the villager's root is from the player's in the hold: ahead, to the player's left (the model's +x side);
/// how far short of that the player's steps begin (and end); how much of that way in it is at a frame of its
/// animation (0 .. 1): the actor is moved by this, the animation's feet are planted against it.
float HugAhead(int sp);
float HugSide(int sp);
float HugStep(int sp);
float HugProgress(float frame);
/// The player's hug for that species made into "vins_hug_live", the villager's into "vins_hugged_live".
/// -> its animation index, or -1.
int HugMakePlayer(int sp);
int HugMakeVillager(int sp);
/// The hug's length in frames; the frames at which both shut and open their eyes.
int HugFrames();
/// The cheek kiss (the relationships' phase 2), by the hug's species rows (the same order): where the villager's root is
/// from the player's in the kiss (ahead, to its left: negative = its right); the steps in (and back); the player's and
/// the villager's animations made for that species; its length; the eyes; how far in the player is at a frame.
float CheekAhead(int sp);
float CheekSide(int sp);
float CheekStep(int sp);
int CheekMakePlayer(int sp);
int CheekMakeVillager(int sp);
int CheekFrames();
int CheekEyesShut();
int CheekEyesOpen();
float CheekProgress(float frame);
/// The hug's frames at which both shut and open their eyes.
int HugEyesShut();
int HugEyesOpen();

} // namespace Native::Port
