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

namespace IsometricMaterials {

enum class Surface : uint8_t { Solid, Grass, Earth, Stone, Brick, Roof, Wood, Metal, Asphalt, Field, Snow };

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
		default: return Solid;
	}
}

} // namespace IsometricMaterials
#endif
