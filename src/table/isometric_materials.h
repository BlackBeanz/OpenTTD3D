/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the
 * terms of the GNU General Public License version 2.
 */

/** @file isometric_materials.h Original, palette-indexed 8x8 texture assets. */
#ifndef ISOMETRIC_MATERIALS_H
#define ISOMETRIC_MATERIALS_H

#include <array>
#include <cstdint>
#include <cstddef>

namespace IsometricMaterials {

enum class Surface : uint8_t { Solid, Grass, Earth, Stone, Brick, Roof, Wood, Metal, Asphalt, Field, Snow, Water, Glass, PaintedMetal, Concrete };

using Texture = std::array<int8_t, 64>;

/** Texture data uses signed offsets within the chosen material's colour ramp.
 * Each row corresponds to eight texels, with nearest-neighbour UV sampling. */
inline constexpr Texture Grass{
	0,0,1,0,-1,0,1,0, 1,0,0,-1,0,0,0,1, 0,-1,0,1,0,1,0,0, 0,1,0,0,0,-1,0,1,
	-1,0,1,0,0,0,1,0, 0,0,0,1,-1,0,0,1, 1,0,-1,0,1,0,0,0, 0,1,0,0,0,1,-1,0
};
inline constexpr Texture Earth{
	0,0,-1,0,0,1,0,0, 0,-1,0,0,1,0,-1,0, 1,0,0,-1,0,0,0,0, 0,0,1,0,0,-1,0,1,
	0,-1,0,0,1,0,0,0, 0,1,0,-1,0,0,1,0, -1,0,0,0,0,-1,0,1, 0,0,1,0,0,0,0,0
};
inline constexpr Texture Stone{
	0,1,0,-1,0,0,1,0, 0,1,1,-1,0,0,0,0, -1,-1,-1,-1,-1,-1,-1,-1, 0,0,0,1,0,-1,0,1,
	1,0,0,0,0,-1,1,0, -1,-1,-1,-1,-1,-1,-1,-1, 0,-1,1,0,0,0,0,1, 0,-1,0,0,1,0,0,0
};
inline constexpr Texture Brick{
	-1,-1,-1,-1,-1,-1,-1,-1, -1,0,0,0,-1,1,0,0, -1,0,1,0,-1,0,0,0, -1,0,0,0,-1,0,0,0,
	-1,-1,-1,-1,-1,-1,-1,-1, 0,0,-1,0,0,0,-1,1, 0,1,-1,0,1,0,-1,0, 0,0,-1,0,0,0,-1,0
};
inline constexpr Texture Roof{
	-1,-1,-1,-1,-1,-1,-1,-1, 0,0,1,0,0,0,1,0, 0,0,1,0,0,0,1,0, -1,-1,-1,-1,-1,-1,-1,-1,
	0,1,0,0,0,1,0,0, 0,1,0,0,0,1,0,0, -1,-1,-1,-1,-1,-1,-1,-1, 0,0,1,0,0,0,1,0
};
inline constexpr Texture Wood{
	-1,0,0,1,0,-1,0,0, -1,0,1,0,0,-1,0,0, -1,0,0,0,1,-1,0,1, -1,0,0,1,0,-1,0,0,
	-1,0,0,0,0,-1,1,0, -1,1,0,0,0,-1,0,0, -1,0,0,1,0,-1,0,0, -1,0,1,0,0,-1,0,0
};
inline constexpr Texture Metal{
	-1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0,
	-1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0
};
inline constexpr Texture Asphalt{
	0,0,0,0,-1,0,0,0, 0,1,0,0,0,0,0,-1, 0,0,0,-1,0,0,0,0, 0,0,0,0,0,1,0,0,
	-1,0,0,0,0,0,0,0, 0,0,1,0,0,0,-1,0, 0,0,0,0,0,0,0,0, 0,-1,0,0,0,1,0,0
};
inline constexpr Texture Field{
	-1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0,
	-1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0, -1,0,1,0,-1,0,1,0
};
inline constexpr Texture Water{
	0,0,1,1,0,-1,-1,0, 0,1,1,0,-1,-1,0,0, 1,1,0,-1,-1,0,0,1, 1,0,-1,-1,0,0,1,1,
	0,-1,-1,0,0,1,1,0, -1,-1,0,0,1,1,0,-1, -1,0,0,1,1,0,-1,-1, 0,0,1,1,0,-1,-1,0
};
inline constexpr Texture Solid{};

inline constexpr const Texture &Get(Surface surface)
{
	switch (surface) {
		case Surface::Grass: return Grass;
		case Surface::Earth: return Earth;
		case Surface::Stone: return Stone;
		case Surface::Brick: return Brick;
		case Surface::Roof: return Roof;
		case Surface::Wood: return Wood;
		case Surface::Metal: return Metal;
		case Surface::Asphalt: return Asphalt;
		case Surface::Field: return Field;
		case Surface::Snow: return Earth;
		case Surface::Water: return Water;
		case Surface::Glass: return Solid;
		case Surface::PaintedMetal: return Metal;
		case Surface::Concrete: return Stone;
		default: return Solid;
	}
}

/** PBR texture channels (0..255, signed tangent normals).
 * Albedo is the original indexed texture, height is converted to tangent
 * normals by periodic central differences, and the other channels are baked
 * per texel from the authored material profile. No runtime RNG or disk IO. */
struct PbrTexel {
	int8_t albedo, normal_x, normal_y;
	uint8_t roughness, metallic, occlusion;
};
using PbrTexture = std::array<PbrTexel, 64>;

struct PbrProfile { int roughness, metallic, bump, cavity; };
inline constexpr PbrProfile Profile(Surface s)
{
	switch (s) {
		case Surface::Grass: return {232,0,19,20};
		case Surface::Earth: return {221,0,24,28};
		case Surface::Stone: return {207,0,32,35};
		case Surface::Brick: return {197,0,32,42};
		case Surface::Roof: return {166,0,22,24};
		case Surface::Wood: return {181,0,20,24};
		case Surface::Metal: return {91,230,12,15};
		case Surface::PaintedMetal: return {108,20,9,8};
		case Surface::Asphalt: return {229,0,18,18};
		case Surface::Field: return {228,0,24,20};
		case Surface::Snow: return {158,0,13,12};
		case Surface::Water: return {38,0,15,0};
		case Surface::Glass: return {49,0,0,0};
		case Surface::Concrete: return {214,0,15,19};
		default: return {220,0,0,0};
	}
}

inline constexpr PbrTexture Bake(Surface s)
{
	const auto &height = Get(s);
	const auto p = Profile(s);
	PbrTexture result{};
	for (int y = 0; y < 8; ++y) {
		for (int x = 0; x < 8; ++x) {
			const int i = y * 8 + x;
			const int h = height[i];
			const int nx = (height[y*8 + ((x+7)&7)] - height[y*8 + ((x+1)&7)]) * p.bump;
			const int ny = (height[((y+7)&7)*8+x] - height[((y+1)&7)*8+x]) * p.bump;
			result[i] = {static_cast<int8_t>(h), static_cast<int8_t>(nx), static_cast<int8_t>(ny),
				static_cast<uint8_t>(p.roughness + (h < 0 ? 8 : 0)),
				static_cast<uint8_t>(p.metallic), static_cast<uint8_t>(255 - (h < 0 ? p.cavity : 0))};
		}
	}
	return result;
}

inline constexpr auto PbrAtlas = [] {
	std::array<PbrTexture, static_cast<std::size_t>(Surface::Concrete)+1> atlas{};
	for (std::size_t i = 0; i < atlas.size(); ++i) atlas[i] = Bake(static_cast<Surface>(i));
	return atlas;
}();

} // namespace IsometricMaterials
#endif
