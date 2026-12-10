#version 460 core
// Sun shadow pass with conservative depth, so early depth testing works (see voxel_shadow.frag).
#define VOXEL_FRONT_FACES
#include "voxel_shadow.frag"
