/*
 * OpenTTD experimental isometric renderer, GPL-2.0.
 */
#ifndef ISOMETRIC_GPU_H
#define ISOMETRIC_GPU_H
#include "gfx_type.h"
#include <span>

/** Coordinates are local to the clipped viewport, in physical pixels.
 * UV and face basis use the same conventions as the CPU material path. */
struct IsometricGpuVertex {
	float x,y,u,v;
	float nx,ny,nz,tx,ty,tz;
	float palette,material,mode;
	float depth; ///< Painter group plus local camera depth, 0 is nearest.
};
struct IsometricGpuLight { float x,y,z,sun; };

/** Returns false before modifying the game framebuffer on any GPU failure.
 * The caller then replays the original CPU faces in order. */
bool DrawIsometricGpuBatch(std::span<const IsometricGpuVertex> vertices,
	const DrawPixelInfo &dpi, IsometricGpuLight light, int phase);
#endif
