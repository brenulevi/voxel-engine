#version 460 core
// Opaque pass for boxes the camera is outside of: same as voxel.frag, but drawn with front faces
// and conservative depth, so early depth testing works (see VoxelRenderer::render).
#define VOXEL_FRONT_FACES
#include "voxel.frag"
