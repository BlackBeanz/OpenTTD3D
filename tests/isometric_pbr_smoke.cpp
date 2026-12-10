/* Standalone material smoke test; no game or graphics dependencies. */
#include "../src/isometric_pbr.h"
#include <cassert>
#include <iostream>

int main()
{
	using namespace IsometricMaterials;
	using namespace IsometricPbr;
	static_assert(PbrAtlas.size() == static_cast<std::size_t>(Surface::Concrete)+1);
	static_assert(PbrAtlas[static_cast<std::size_t>(Surface::Metal)][0].metallic > 200);
	static_assert(PbrAtlas[static_cast<std::size_t>(Surface::Grass)][0].metallic == 0);
	for (const auto &map : PbrAtlas) {
		assert(map.size() == 64);
		for (const auto &t : map) {
			assert(t.roughness > 0);
			assert(t.occlusion > 0);
			assert(std::abs(t.normal_x) <= 64 && std::abs(t.normal_y) <= 64);
			const auto night = Shade({120,110,100},t,{0,0,1},{1,0,0},{0,0,1},0);
			const auto day = Shade({120,110,100},t,{0,0,1},{1,0,0},{0,0,1},1);
			assert(day.r >= night.r && day.g >= night.g && day.b >= night.b);
		}
	}
	for (int i = 0; i < 256; ++i) assert(std::abs(static_cast<int>(Srgb(Linear(i)))-i) <= 1);
	std::cout << "Isometric PBR material smoke test passed\n";
}
