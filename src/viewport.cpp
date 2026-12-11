/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file viewport.cpp Handling of all viewports.
 *
 * \verbatim
 * The in-game coordinate system looks like this *
 *                                               *
 *                    ^ Z                        *
 *                    |                          *
 *                    |                          *
 *                    |                          *
 *                    |                          *
 *                 /     \                       *
 *              /           \                    *
 *           /                 \                 *
 *        /                       \              *
 *   X <                             > Y         *
 * \endverbatim
 */

/**
 * @defgroup vp_column_row Rows and columns in the viewport
 *
 * Columns are vertical sections of the viewport that are half a tile wide.
 * The origin, i.e. column 0, is through the northern and southern most tile.
 * This means that the column of e.g. Tile(0, 0) and Tile(100, 100) are in
 * column number 0. The negative columns are towards the left of the screen,
 * or towards the west, whereas the positive ones are towards respectively
 * the right and east.
 * With half a tile wide is meant that the next column of tiles directly west
 * or east of the centre line are respectively column -1 and 1. Their tile
 * centers are only half a tile from the center of their adjoining tile when
 * looking only at the X-coordinate.
 *
 * \verbatim
 *        ╳        *
 *       ╱ ╲       *
 *      ╳ 0 ╳      *
 *     ╱ ╲ ╱ ╲     *
 *    ╳-1 ╳ 1 ╳    *
 *   ╱ ╲ ╱ ╲ ╱ ╲   *
 *  ╳-2 ╳ 0 ╳ 2 ╳  *
 *   ╲ ╱ ╲ ╱ ╲ ╱   *
 *    ╳-1 ╳ 1 ╳    *
 *     ╲ ╱ ╲ ╱     *
 *      ╳ 0 ╳      *
 *       ╲ ╱       *
 *        ╳        *
 * \endverbatim
 *
 *
 * Rows are horizontal sections of the viewport, also half a tile wide.
 * This time the northern most tile on the map defines 0 and
 * everything south of that has a positive number.
 */

#include "stdafx.h"
#include "core/backup_type.hpp"
#include "landscape.h"
#include "gfx_func.h"
#include <cstdlib>
#include <cmath>
#include "timer/timer_game_tick.h"
#include "viewport_func.h"
#include "table/isometric_materials.h"
#include "isometric_pbr.h"
#include "isometric_material_hd.h"
#include "isometric_gpu.h"
#include "debug.h"
#include <chrono>
#include <unordered_map>
#include "station_base.h"
#include "station_func.h"
#include "waypoint_base.h"
#include "town.h"
#include "signs_base.h"
#include "signs_func.h"
#include "vehicle_base.h"
#include "vehicle_gui.h"
#include "blitter/factory.hpp"
#include "spritecache.h"
#include "strings_func.h"
#include "zoom_func.h"
#include "vehicle_func.h"
#include "company_func.h"
#include "waypoint_func.h"
#include "window_func.h"
#include "tilehighlight_func.h"
#include "window_gui.h"
#include "linkgraph/linkgraph_gui.h"
#include "viewport_kdtree.h"
#include "town_kdtree.h"
#include "viewport_sprite_sorter.h"
#include "bridge_map.h"
#include "command_func.h"
#include "network/network_func.h"
#include "framerate_type.h"
#include "viewport_cmd.h"

#include <forward_list>
#include <stack>

#include "widgets/vehicle_widget.h"

#include "table/strings.h"
#include "table/string_colours.h"

#include "safeguards.h"

Point _tile_fract_coords;


ViewportSignKdtree _viewport_sign_kdtree{};
static int _viewport_sign_maxwidth = 0;


static const int MAX_TILE_EXTENT_LEFT   = ZOOM_BASE * TILE_PIXELS;                     ///< Maximum left   extent of tile relative to north corner.
static const int MAX_TILE_EXTENT_RIGHT  = ZOOM_BASE * TILE_PIXELS;                     ///< Maximum right  extent of tile relative to north corner.
static const int MAX_TILE_EXTENT_TOP    = ZOOM_BASE * MAX_BUILDING_PIXELS;             ///< Maximum top    extent of tile relative to north corner (not considering bridges).
static const int MAX_TILE_EXTENT_BOTTOM = ZOOM_BASE * (TILE_PIXELS + 2 * TILE_HEIGHT); ///< Maximum bottom extent of tile relative to north corner (worst case: #SLOPE_STEEP_N).

struct StringSpriteToDraw {
	std::string string;
	uint16_t width;
	Colours colour;
	ViewportStringFlags flags;
	int32_t x;
	int32_t y;
};

struct TileSpriteToDraw {
	bool mesh = false; ///< Procedural ground instead of a sprite; x/y are world coordinates.
	uint8_t mesh_bits = 0;
	uint8_t mesh_background = 0;
	uint8_t mesh_reserved = 0; ///< Native reservation bits, for optional visual tint.
	uint8_t mesh_rail_style = 0; ///< 0 conventional, 1 monorail, 2 maglev.
	SpriteID image;
	PaletteID pal;
	const SubSprite *sub;           ///< only draw a rectangular part of the sprite
	int32_t x;                        ///< screen X coordinate of sprite
	int32_t y;                        ///< screen Y coordinate of sprite
};

struct ChildScreenSpriteToDraw {
	SpriteID image;
	PaletteID pal;
	const SubSprite *sub;           ///< only draw a rectangular part of the sprite
	int32_t x;
	int32_t y;
	bool relative;
	int next;                       ///< next child to draw (-1 at the end)
};

/** Enumeration of multi-part foundations */
enum class FoundationPart : uint8_t {
	None = 0xFF, ///< Neither foundation nor groundsprite drawn yet.
	Normal = 0, ///< First part (normal foundation or no foundation)
	Halftile = 1, ///< Second part (halftile foundation)
	End, ///< End marker.
};

/**
 * Mode of "sprite combining"
 * @see StartSpriteCombine
 */
enum class SpriteCombineMode : uint8_t {
	None, ///< Every #AddSortableSpriteToDraw start its own bounding box
	Pending, ///< %Sprite combining will start with the next unclipped sprite.
	Active, ///< %Sprite combining is active. #AddSortableSpriteToDraw outputs child sprites.
};

typedef std::vector<TileSpriteToDraw> TileSpriteToDrawVector;
typedef std::vector<StringSpriteToDraw> StringSpriteToDrawVector;
typedef std::vector<ParentSpriteToDraw> ParentSpriteToDrawVector;
typedef std::vector<ChildScreenSpriteToDraw> ChildScreenSpriteToDrawVector;

constexpr int LAST_CHILD_NONE = -1; ///< There is no last_child to fill.
constexpr int LAST_CHILD_PARENT = -2; ///< Fill last_child of the most recent parent sprite.

/** Procedural models use native world-space parent bounds and sort order. */
/* A separate caster list keeps shadows visible when the model itself is clipped. */
enum class IsometricCasterShape : uint8_t { Box, Conifer, Broadleaf, PitchedRoof, Rock };
struct IsometricCaster {
	int x0, y0, z0, x1, y1, z1;
	IsometricCasterShape shape=IsometricCasterShape::Box;
	size_t parent_index=static_cast<size_t>(-1);
};

struct IsometricModel {
	size_t parent_index;
	IsometricAssetKind kind;
	uint8_t material;
	uint8_t direction;
	int depth_anchor;
};

/** Data structure storing rendering information */
struct ViewportDrawer {
	DrawPixelInfo dpi;

	StringSpriteToDrawVector string_sprites_to_draw;
	TileSpriteToDrawVector tile_sprites_to_draw;
	std::vector<IsometricModel> isometric_models;
	std::vector<IsometricCaster> isometric_casters;
	std::vector<Coord3D<int>> isometric_lamps;
	ParentSpriteToDrawVector parent_sprites_to_draw;
	ParentSpriteToSortVector parent_sprites_to_sort; ///< Parent sprite pointer array used for sorting
	ChildScreenSpriteToDrawVector child_screen_sprites_to_draw;

	int last_child;

	SpriteCombineMode combine_sprites; ///< Current mode of "sprite combining". @see StartSpriteCombine

	FoundationPart foundation_part; ///< Currently active foundation for ground sprite drawing.
	EnumIndexArray<int, FoundationPart, FoundationPart::End> foundation; ///< Foundation sprites (index into parent_sprites_to_draw).
	EnumIndexArray<int, FoundationPart, FoundationPart::End> last_foundation_child; ///< Tail of ChildSprite list of the foundations. (index into child_screen_sprites_to_draw)
	EnumIndexArray<Point, FoundationPart, FoundationPart::End> foundation_offset; ///< Pixel offset for ground sprites on the foundations.
};

static bool MarkViewportDirty(const Viewport &vp, int left, int top, int right, int bottom);

static ViewportDrawer _vd;

bool IsometricMeshEnabled()
{
	/* Read once; this is a client-side visual option, not simulation state. */
	static const bool enabled = std::getenv("OPENTTD_CLASSIC_GRAPHICS") == nullptr;
	return enabled && _settings_client.gui.isometric_meshes;
}

/* A lower-looking mesh projection preserves native tile anchors. Static
 * object heights gain 50% (up to 32 world units), while the native terrain,
 * rails, bridges, vehicle motion and picking projection remain unchanged. */
static constexpr int ISOMETRIC_NO_DEPTH_ANCHOR = -32768;
static constexpr int ISOMETRIC_MAX_EXTRA_HEIGHT = 32;
static bool IsometricDepthEnabled()
{
	static const bool classic = std::getenv("OPENTTD_CLASSIC_CAMERA") != nullptr;
	return IsometricMeshEnabled() && !classic;
}

static int IsometricExtraHeight(int z, int anchor)
{
	if (anchor == ISOMETRIC_NO_DEPTH_ANCHOR || !IsometricDepthEnabled()) return 0;
	static const bool deeper = std::getenv("OPENTTD_DEEP_CAMERA") != nullptr;
	return std::clamp(((z - anchor) * (deeper ? 3 : 2) + 2) / 4, 0, ISOMETRIC_MAX_EXTRA_HEIGHT);
}

static int IsometricDepthPadding()
{
	return IsometricDepthEnabled() ? ISOMETRIC_MAX_EXTRA_HEIGHT * ZOOM_BASE : 0;
}

static int IsometricModelAnchor(IsometricAssetKind kind, int origin_z, int bottom_z)
{
	switch (kind) {
		case IsometricAssetKind::House:
		case IsometricAssetKind::Tree:
		case IsometricAssetKind::Industry: return bottom_z;
		case IsometricAssetKind::DepotWall:
		case IsometricAssetKind::DepotRoof: return origin_z;
		default: return ISOMETRIC_NO_DEPTH_ANCHOR;
	}
}

/* 48 half-hour visual phases, 30 native game days per visual day.
 * The saved simulation tick is authoritative; no clock or RNG is mutated. */
static constexpr uint64_t VISUAL_DAY_TICKS = 30 * Ticks::DAY_TICKS;
static constexpr int VISUAL_PHASES = 48;
static constexpr int SHADOW_PADDING = 4 * TILE_SIZE * ZOOM_BASE;

static int IsometricLightPhase()
{
	static const bool fixed = std::getenv("OPENTTD_STATIC_LIGHTING") != nullptr;
	if (fixed || !_settings_client.gui.isometric_daynight || _game_mode != GameMode::Normal) return 24;
	return static_cast<int>((TimerGameTick::counter % VISUAL_DAY_TICKS) * VISUAL_PHASES / VISUAL_DAY_TICKS + 16) % VISUAL_PHASES;
}

static double IsometricSunX(double angle) { return 0.55 + 0.70 * std::cos(angle); }
static constexpr double ISOMETRIC_SUN_Y = -0.45;

struct IsometricLighting {
	uint8_t red, green, blue;
	double shadow_x, shadow_y, sunlight;
};

static IsometricLighting GetIsometricLighting()
{
	const double angle = (IsometricLightPhase() - 12) * 6.283185307179586 / VISUAL_PHASES;
	const double sun = std::sin(angle);
	const double day = std::clamp((sun + 0.10) / 0.75, 0.0, 1.0);
	const double smooth = day * day * (3.0 - 2.0 * day);
	const double warm = sun > 0.0 ? std::clamp(1.0 - sun * 3.0, 0.0, 1.0) * smooth : 0.0;
	const double length = std::clamp(1.15 - sun, 0.15, 1.0);
	return {
		static_cast<uint8_t>(82 + 173 * smooth),
		static_cast<uint8_t>(100 + 155 * smooth - 20 * warm),
		static_cast<uint8_t>(145 + 110 * smooth - 45 * warm),
		-IsometricSunX(angle) * length, -ISOMETRIC_SUN_Y * length, sun
	};
}

static bool IsometricNightLightsEnabled()
{
	static const bool disabled=std::getenv("OPENTTD_NO_NIGHT_LIGHTS")!=nullptr;
	return !disabled && _settings_client.gui.isometric_night_lights && GetIsometricLighting().sunlight<0.12;
}

static bool IsometricShadowsEnabled(ZoomLevel zoom)
{
	static const bool disabled = std::getenv("OPENTTD_NO_SHADOWS") != nullptr;
	return IsometricMeshEnabled() && !disabled && _settings_client.gui.isometric_shadows && zoom <= ZoomLevel::Out4x;
}

void UpdateIsometricLighting()
{
	if (!IsometricMeshEnabled() || BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 0) return;
	static int last_phase = -1;
	const int phase = IsometricLightPhase();
	if (phase == last_phase) return;
	last_phase = phase;
	/* Invalidate whole viewports, not the surrounding GUI. This prevents stale
	 * strips of light when the map is scrolled or only partially repainted. */
	for (const Window *w : Window::Iterate()) {
		if (w->viewport == nullptr || w->IsShaded()) continue;
		const auto &vp = *w->viewport;
		MarkViewportDirty(vp, vp.virtual_left, vp.virtual_top, vp.virtual_left + vp.virtual_width, vp.virtual_top + vp.virtual_height);
	}
}

static bool IsRoadSurface(IsometricSurface surface)
{
	return surface == IsometricSurface::RoadX || surface == IsometricSurface::RoadY ||
		surface == IsometricSurface::UrbanRoadX || surface == IsometricSurface::UrbanRoadY ||
		surface == IsometricSurface::BareRoadX || surface == IsometricSurface::BareRoadY || surface == IsometricSurface::RoadNetwork;
}

static bool IsRailSurface(IsometricSurface surface)
{
	return surface == IsometricSurface::RailX || surface == IsometricSurface::RailY ||
		surface == IsometricSurface::BareRailX || surface == IsometricSurface::BareRailY || surface == IsometricSurface::RailNetwork || surface == IsometricSurface::StationTrack || surface==IsometricSurface::Crossing;
}

static bool IsometricDetailedModels();

static uint32_t TerrainDetailSeed(int x,int y)
{
	uint32_t seed=static_cast<uint32_t>(x/TILE_SIZE)*73856093u^static_cast<uint32_t>(y/TILE_SIZE)*19349663u^0x9e3779b9u;
	seed=(seed^(seed>>16))*0x7feb352du;
	seed=(seed^(seed>>15))*0x846ca68bu;
	return seed^(seed>>16);
}

static void AddIsometricTerrainDecorations(const TileInfo *ti,IsometricSurface surface,uint8_t density)
{
	static const bool disabled=std::getenv("OPENTTD_NO_TERRAIN_DETAILS")!=nullptr;
	if(disabled || !IsometricDetailedModels() || ti->tileh!=SLOPE_FLAT || GetTileType(ti->tile)!=TileType::Clear)return;
	const uint32_t seed=TerrainDetailSeed(ti->x,ti->y);
	auto at=[&](int n){return 3+static_cast<int>((seed>>(n%24))%9);};
	const bool rock=surface==IsometricSurface::Rock || surface==IsometricSurface::Rough;
	const bool grass=density>=1 && density<=3 && (seed&7u)==0;
	if(!rock && !grass)return;
	const int count=surface==IsometricSurface::Rock?2:1;
	for(int i=0;i<count;++i) {
		const int x=ti->x+at(i*5),y=ti->y+at(i*5+9),r=surface==IsometricSurface::Rock?2:1;
		const int h=rock?1+static_cast<int>((seed>>(i*4+3))%3):1;
		const SpriteBounds bounds{{},{static_cast<uint8_t>(2*r),static_cast<uint8_t>(2*r),static_cast<uint8_t>(h)},{}};
		AddIsometricAsset(x-r,y-r,ti->z,bounds,rock?IsometricAssetKind::TerrainRock:IsometricAssetKind::TerrainGrass);
	}
}

bool IsometricPlanarSurface(const TileInfo *ti)
{
	return ti->tileh==SLOPE_FLAT || ti->tileh==SLOPE_NE || ti->tileh==SLOPE_NW || ti->tileh==SLOPE_SE || ti->tileh==SLOPE_SW;
}

bool AddIsometricGround(const TileInfo *ti, uint8_t density)
{
	if (!IsometricMeshEnabled() || ti->tile == INVALID_TILE || _vd.foundation_part != FoundationPart::None) return false;
	const auto type = GetTileType(ti->tile);
	const bool road = IsRoadSurface(static_cast<IsometricSurface>(density));
	const bool rail = IsRailSurface(static_cast<IsometricSurface>(density));
	const auto surface = static_cast<IsometricSurface>(density);
	const bool water = surface == IsometricSurface::Sea || surface == IsometricSurface::Canal || surface == IsometricSurface::River;
	if (road || rail) {
		if (!IsometricPlanarSurface(ti) || (type != (road ? TileType::Road : TileType::Railway) && !(surface == IsometricSurface::StationTrack && type == TileType::Station) && !(surface==IsometricSurface::Crossing && type==TileType::Road))) return false;
	} else if (water) {
		if (ti->tileh != SLOPE_FLAT || type != TileType::Water) return false;
	} else if (type != TileType::Clear && type != TileType::Trees) {
		return false;
	}
	auto &ground = _vd.tile_sprites_to_draw.emplace_back();
	ground.mesh = true;
	ground.x = ti->x;
	ground.y = ti->y;
	ground.pal = density;
	if(type==TileType::Clear)AddIsometricTerrainDecorations(ti,surface,density);
	return true;
}

bool AddIsometricSurface(const TileInfo *ti, IsometricSurface surface)
{
	return AddIsometricGround(ti, static_cast<uint8_t>(surface));
}

bool AddIsometricNetwork(const TileInfo *ti, IsometricSurface surface, uint8_t bits, uint8_t background, uint8_t reserved, uint8_t rail_style)
{
	if (!AddIsometricSurface(ti,surface)) return false;
	auto &ground = _vd.tile_sprites_to_draw.back();
	ground.mesh_bits = bits;
	ground.mesh_background = background;
	ground.mesh_reserved = reserved & bits;
	ground.mesh_rail_style = rail_style;
	return true;
}

TileHighlightData _thd;
static TileInfo _cur_ti;
bool _draw_bounding_boxes = false;
bool _draw_dirty_blocks = false;
uint _dirty_block_colour = 0;
static VpSpriteSorter _vp_sprite_sorter = nullptr;

static Point MapXYZToViewport(const Viewport &vp, int x, int y, int z)
{
	Point p = RemapCoords(x, y, z);
	p.x -= vp.virtual_width / 2;
	p.y -= vp.virtual_height / 2;
	return p;
}

/**
 * Initialize viewport of the window for use.
 * @param w Window to use/display the viewport in
 * @param x Offset of left edge of viewport with respect to left edge window \a w
 * @param y Offset of top edge of viewport with respect to top edge window \a w
 * @param width Width of the viewport
 * @param height Height of the viewport
 * @param focus Either the tile index or vehicle ID to focus.
 * @param zoom Zoomlevel to display
 */
void InitializeWindowViewport(Window *w, int x, int y,
	int width, int height, std::variant<TileIndex, VehicleID> focus, ZoomLevel zoom)
{
	assert(w->viewport == nullptr);

	auto vp = std::make_unique<ViewportData>();

	vp->left = x + w->left;
	vp->top = y + w->top;
	vp->width = width;
	vp->height = height;

	vp->zoom = Clamp(zoom, _settings_client.gui.zoom_min, _settings_client.gui.zoom_max);

	vp->virtual_width = ScaleByZoom(width, zoom);
	vp->virtual_height = ScaleByZoom(height, zoom);

	Point pt;

	if (std::holds_alternative<VehicleID>(focus)) {
		const Vehicle *veh;

		vp->follow_vehicle = std::get<VehicleID>(focus);
		veh = Vehicle::Get(vp->follow_vehicle)->GetMovingFront();
		pt = MapXYZToViewport(*vp, veh->x_pos, veh->y_pos, veh->z_pos);
	} else {
		TileIndex tile = std::get<TileIndex>(focus);
		if (tile == INVALID_TILE) {
			/* No tile? Use center of main viewport. */
			const Window *mw = GetMainWindow();

			/* center on same place as main window (zoom is maximum, no adjustment needed) */
			pt.x = mw->viewport->scrollpos_x + mw->viewport->virtual_width / 2;
			pt.x -= vp->virtual_width / 2;
			pt.y = mw->viewport->scrollpos_y + mw->viewport->virtual_height / 2;
			pt.y -= vp->virtual_height / 2;
		} else {
			x = TileX(tile) * TILE_SIZE;
			y = TileY(tile) * TILE_SIZE;
			pt = MapXYZToViewport(*vp, x, y, GetSlopePixelZ(x, y));
		}
		vp->follow_vehicle = VehicleID::Invalid();
	}

	vp->scrollpos_x = pt.x;
	vp->scrollpos_y = pt.y;
	vp->dest_scrollpos_x = pt.x;
	vp->dest_scrollpos_y = pt.y;

	vp->overlay = nullptr;

	vp->virtual_left = 0;
	vp->virtual_top = 0;

	w->viewport = std::move(vp);
}

static Point _vp_move_offs;

static void DoSetViewportPosition(Window::IteratorToFront it, int left, int top, int width, int height)
{
	for (; !it.IsEnd(); ++it) {
		const Window *w = *it;
		if (left + width > w->left &&
				w->left + w->width > left &&
				top + height > w->top &&
				w->top + w->height > top) {

			if (left < w->left) {
				DoSetViewportPosition(it, left, top, w->left - left, height);
				DoSetViewportPosition(it, left + (w->left - left), top, width - (w->left - left), height);
				return;
			}

			if (left + width > w->left + w->width) {
				DoSetViewportPosition(it, left, top, (w->left + w->width - left), height);
				DoSetViewportPosition(it, left + (w->left + w->width - left), top, width - (w->left + w->width - left), height);
				return;
			}

			if (top < w->top) {
				DoSetViewportPosition(it, left, top, width, (w->top - top));
				DoSetViewportPosition(it, left, top + (w->top - top), width, height - (w->top - top));
				return;
			}

			if (top + height > w->top + w->height) {
				DoSetViewportPosition(it, left, top, width, (w->top + w->height - top));
				DoSetViewportPosition(it, left, top + (w->top + w->height - top), width, height - (w->top + w->height - top));
				return;
			}

			return;
		}
	}

	{
		int xo = _vp_move_offs.x;
		int yo = _vp_move_offs.y;

		if (abs(xo) >= width || abs(yo) >= height) {
			/* fully_outside */
			RedrawScreenRect(left, top, left + width, top + height);
			return;
		}

		GfxScroll(left, top, width, height, xo, yo);

		if (xo > 0) {
			RedrawScreenRect(left, top, xo + left, top + height);
			left += xo;
			width -= xo;
		} else if (xo < 0) {
			RedrawScreenRect(left + width + xo, top, left + width, top + height);
			width += xo;
		}

		if (yo > 0) {
			RedrawScreenRect(left, top, width + left, top + yo);
		} else if (yo < 0) {
			RedrawScreenRect(left, top + height + yo, width + left, top + height);
		}
	}
}

static void SetViewportPosition(Window *w, int x, int y)
{
	Viewport &vp = *w->viewport;
	int old_left = vp.virtual_left;
	int old_top = vp.virtual_top;
	int i;
	int left, top, width, height;

	vp.virtual_left = x;
	vp.virtual_top = y;

	/* Viewport is bound to its left top corner, so it must be rounded down (UnScaleByZoomLower)
	 * else glitch described in FS#1412 will happen (offset by 1 pixel with zoom level > NORMAL)
	 */
	old_left = UnScaleByZoomLower(old_left, vp.zoom);
	old_top = UnScaleByZoomLower(old_top, vp.zoom);
	x = UnScaleByZoomLower(x, vp.zoom);
	y = UnScaleByZoomLower(y, vp.zoom);

	old_left -= x;
	old_top -= y;

	if (old_top == 0 && old_left == 0) return;

	_vp_move_offs.x = old_left;
	_vp_move_offs.y = old_top;

	left = vp.left;
	top = vp.top;
	width = vp.width;
	height = vp.height;

	if (left < 0) {
		width += left;
		left = 0;
	}

	i = left + width - _screen.width;
	if (i >= 0) width -= i;

	if (width > 0) {
		if (top < 0) {
			height += top;
			top = 0;
		}

		i = top + height - _screen.height;
		if (i >= 0) height -= i;

		if (height > 0) {
			Window::IteratorToFront it(w);
			++it;
			DoSetViewportPosition(it, left, top, width, height);
		}
	}
}

/**
 * Is a xy position inside the viewport of the window?
 * @param w Window to examine its viewport
 * @param x X coordinate of the xy position
 * @param y Y coordinate of the xy position
 * @return Pointer to the viewport if the xy position is in the viewport of the window,
 *         otherwise \c nullptr is returned.
 */
Viewport *IsPtInWindowViewport(const Window *w, int x, int y)
{
	if (w->viewport == nullptr) return nullptr;

	const Viewport &vp = *w->viewport;
	if (IsInsideMM(x, vp.left, vp.left + vp.width) && IsInsideMM(y, vp.top, vp.top + vp.height)) return w->viewport.get();

	return nullptr;
}

/**
 * Translate screen coordinate in a viewport to underlying tile coordinate.
 *
 * Returns exact point of the map that is visible in the given place
 * of the viewport (3D perspective), height of tiles and foundations matter.
 *
 * @param vp  Viewport that contains the (\a x, \a y) screen coordinate
 * @param x   Screen x coordinate, distance in pixels from the left edge of viewport frame
 * @param y   Screen y coordinate, distance in pixels from the top edge of viewport frame
 * @param clamp_to_map Clamp the coordinate outside of the map to the closest, non-void tile within the map
 * @return Tile coordinate or (-1, -1) if given x or y is not within viewport frame
 */
Point TranslateXYToTileCoord(const Viewport &vp, int x, int y, bool clamp_to_map)
{
	if (!IsInsideBS(x, vp.left, vp.width) || !IsInsideBS(y, vp.top, vp.height)) {
		Point pt = { -1, -1 };
		return pt;
	}

	return InverseRemapCoords2(
			ScaleByZoom(x - vp.left, vp.zoom) + vp.virtual_left,
			ScaleByZoom(y - vp.top, vp.zoom) + vp.virtual_top, clamp_to_map);
}

/* When used for zooming, check area below current coordinates (x,y)
 * and return the tile of the zoomed out/in position (zoom_x, zoom_y)
 * when you just want the tile, make x = zoom_x and y = zoom_y */
static Point GetTileFromScreenXY(int x, int y, int zoom_x, int zoom_y)
{
	if (Window *w = FindWindowFromPt(x, y); w != nullptr) {
		if (Viewport *vp = IsPtInWindowViewport(w, x, y); vp != nullptr) {
			return TranslateXYToTileCoord(*vp, zoom_x, zoom_y);
		}
	}

	return {-1, -1};
}

Point GetTileBelowCursor()
{
	return GetTileFromScreenXY(_cursor.pos.x, _cursor.pos.y, _cursor.pos.x, _cursor.pos.y);
}


Point GetTileZoomCenterWindow(bool in, Window * w)
{
	int x, y;
	const Viewport &vp = *w->viewport;

	if (in) {
		x = ((_cursor.pos.x - vp.left) >> 1) + (vp.width >> 2);
		y = ((_cursor.pos.y - vp.top) >> 1) + (vp.height >> 2);
	} else {
		x = vp.width - (_cursor.pos.x - vp.left);
		y = vp.height - (_cursor.pos.y - vp.top);
	}
	/* Get the tile below the cursor and center on the zoomed-out center */
	return GetTileFromScreenXY(_cursor.pos.x, _cursor.pos.y, x + vp.left, y + vp.top);
}

/**
 * Update the status of the zoom-buttons according to the zoom-level
 * of the viewport. This will update their status and invalidate accordingly
 * @param w Window pointer to the window that has the zoom buttons
 * @param vp pointer to the viewport whose zoom-level the buttons represent
 * @param widget_zoom_in widget index for window with zoom-in button
 * @param widget_zoom_out widget index for window with zoom-out button
 */
void HandleZoomMessage(Window *w, const Viewport &vp, WidgetID widget_zoom_in, WidgetID widget_zoom_out)
{
	w->SetWidgetDisabledState(widget_zoom_in, vp.zoom <= _settings_client.gui.zoom_min);
	w->SetWidgetDirty(widget_zoom_in);

	w->SetWidgetDisabledState(widget_zoom_out, vp.zoom >= _settings_client.gui.zoom_max);
	w->SetWidgetDirty(widget_zoom_out);
}

/**
 * Schedules a tile sprite for drawing.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param x position x (world coordinates) of the sprite.
 * @param y position y (world coordinates) of the sprite.
 * @param z position z (world coordinates) of the sprite.
 * @param sub Only draw a part of the sprite.
 * @param extra_offs_x Pixel X offset for the sprite position.
 * @param extra_offs_y Pixel Y offset for the sprite position.
 */
static void AddTileSpriteToDraw(SpriteID image, PaletteID pal, int32_t x, int32_t y, int z, const SubSprite *sub = nullptr, int extra_offs_x = 0, int extra_offs_y = 0)
{
	assert((image & SPRITE_MASK) < MAX_SPRITES);

	TileSpriteToDraw &ts = _vd.tile_sprites_to_draw.emplace_back();
	ts.image = image;
	ts.pal = pal;
	ts.sub = sub;
	Point pt = RemapCoords(x, y, z);
	ts.x = pt.x + extra_offs_x;
	ts.y = pt.y + extra_offs_y;
}

/**
 * Adds a child sprite to the active foundation.
 *
 * The pixel offset of the sprite relative to the ParentSprite is the sum of the offset passed to OffsetGroundSprite() and extra_offs_?.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param sub Only draw a part of the sprite.
 * @param foundation_part Foundation part.
 * @param extra_offs_x Pixel X offset for the sprite position.
 * @param extra_offs_y Pixel Y offset for the sprite position.
 */
static void AddChildSpriteToFoundation(SpriteID image, PaletteID pal, const SubSprite *sub, FoundationPart foundation_part, int extra_offs_x, int extra_offs_y)
{
	assert(foundation_part < FoundationPart::End);
	assert(_vd.foundation[foundation_part] != -1);
	Point offs = _vd.foundation_offset[foundation_part];

	/* Change the active ChildSprite list to the one of the foundation */
	AutoRestoreBackup backup(_vd.last_child, _vd.last_foundation_child[foundation_part]);
	AddChildSpriteScreen(image, pal, offs.x + extra_offs_x, offs.y + extra_offs_y, false, sub, false, false);
}

/**
 * Draws a ground sprite at a specific world-coordinate relative to the current tile.
 * If the current tile is drawn on top of a foundation the sprite is added as child sprite to the "foundation"-ParentSprite.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param x position x (world coordinates) of the sprite relative to current tile.
 * @param y position y (world coordinates) of the sprite relative to current tile.
 * @param z position z (world coordinates) of the sprite relative to current tile.
 * @param sub Only draw a part of the sprite.
 * @param extra_offs_x Pixel X offset for the sprite position.
 * @param extra_offs_y Pixel Y offset for the sprite position.
 */
void DrawGroundSpriteAt(SpriteID image, PaletteID pal, int32_t x, int32_t y, int z, const SubSprite *sub, int extra_offs_x, int extra_offs_y)
{
	/* Switch to first foundation part, if no foundation was drawn */
	if (_vd.foundation_part == FoundationPart::None) _vd.foundation_part = FoundationPart::Normal;

	if (_vd.foundation[_vd.foundation_part] != -1) {
		Point pt = RemapCoords(x, y, z);
		AddChildSpriteToFoundation(image, pal, sub, _vd.foundation_part, pt.x + extra_offs_x * ZOOM_BASE, pt.y + extra_offs_y * ZOOM_BASE);
	} else {
		AddTileSpriteToDraw(image, pal, _cur_ti.x + x, _cur_ti.y + y, _cur_ti.z + z, sub, extra_offs_x * ZOOM_BASE, extra_offs_y * ZOOM_BASE);
	}
}

/**
 * Draws a ground sprite for the current tile.
 * If the current tile is drawn on top of a foundation the sprite is added as child sprite to the "foundation"-ParentSprite.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param sub Only draw a part of the sprite.
 * @param extra_offs_x Pixel X offset for the sprite position.
 * @param extra_offs_y Pixel Y offset for the sprite position.
 */
void DrawGroundSprite(SpriteID image, PaletteID pal, const SubSprite *sub, int extra_offs_x, int extra_offs_y)
{
	DrawGroundSpriteAt(image, pal, 0, 0, 0, sub, extra_offs_x, extra_offs_y);
}

/**
 * Get the next foundation part
 * @param foundation_part The current foundation part.
 * @return The next foundation part.
 */
static FoundationPart GetNextFoundationPart(FoundationPart foundation_part)
{
	switch (foundation_part) {
		case FoundationPart::None: return FoundationPart::Normal;
		case FoundationPart::Normal: return FoundationPart::Halftile;
		default: NOT_REACHED();
	}
}

/**
 * Called when a foundation has been drawn for the current tile.
 * Successive ground sprites for the current tile will be drawn as child sprites of the "foundation"-ParentSprite, not as TileSprites.
 *
 * @param x sprite x-offset (screen coordinates) of ground sprites relative to the "foundation"-ParentSprite.
 * @param y sprite y-offset (screen coordinates) of ground sprites relative to the "foundation"-ParentSprite.
 */
void OffsetGroundSprite(int x, int y)
{
	/* Switch to next foundation part */
	_vd.foundation_part = GetNextFoundationPart(_vd.foundation_part);

	/* _vd.last_child is LAST_CHILD_NONE if foundation sprite was clipped by the viewport bounds */
	if (_vd.last_child != LAST_CHILD_NONE) _vd.foundation[_vd.foundation_part] = static_cast<uint>(_vd.parent_sprites_to_draw.size()) - 1;

	_vd.foundation_offset[_vd.foundation_part].x = x * ZOOM_BASE;
	_vd.foundation_offset[_vd.foundation_part].y = y * ZOOM_BASE;
	_vd.last_foundation_child[_vd.foundation_part] = _vd.last_child;
}

/**
 * Adds a child sprite to a parent sprite.
 * In contrast to "AddChildSpriteScreen()" the sprite position is in world coordinates
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param x position x of the sprite.
 * @param y position y of the sprite.
 * @param z position z of the sprite.
 * @param sub Only draw a part of the sprite.
 */
static void AddCombinedSprite(SpriteID image, PaletteID pal, int x, int y, int z, const SubSprite *sub)
{
	Point pt = RemapCoords(x, y, z);
	const Sprite *spr = GetSprite(image & SPRITE_MASK, SpriteType::Normal);

	if (pt.x + spr->x_offs >= _vd.dpi.left + _vd.dpi.width ||
			pt.x + spr->x_offs + spr->width <= _vd.dpi.left ||
			pt.y + spr->y_offs >= _vd.dpi.top + _vd.dpi.height ||
			pt.y + spr->y_offs + spr->height <= _vd.dpi.top)
		return;

	const ParentSpriteToDraw &pstd = _vd.parent_sprites_to_draw.back();
	AddChildSpriteScreen(image, pal, pt.x - pstd.left, pt.y - pstd.top, false, sub, false);
}

/**
 * Draw a (transparent) sprite at given coordinates with a given bounding box.
 * The bounding box extends from (x + bb_offset_x, y + bb_offset_y, z + bb_offset_z) to (x + w - 1, y + h - 1, z + dz - 1), both corners included.
 * Bounding boxes with bb_offset_x == w or bb_offset_y == h or bb_offset_z == dz are allowed and produce thin slices.
 *
 * @note Bounding boxes are normally specified with bb_offset_x = bb_offset_y = bb_offset_z = 0. The extent of the bounding box in negative direction is
 *       defined by the sprite offset in the grf file.
 *       However if modifying the sprite offsets is not suitable (e.g. when using existing graphics), the bounding box can be tuned by bb_offset.
 *
 * @pre w >= bb_offset_x, h >= bb_offset_y, dz >= bb_offset_z. Else w, h or dz are ignored.
 *
 * @param image the image to combine and draw,
 * @param pal the provided palette,
 * @param x position X (world) of the sprite,
 * @param y position Y (world) of the sprite,
 * @param z position Z (world) of the sprite,
 * @param bounds Bounding box extent towards positive X/Y/Z (world).
 * @param transparent if true, switch the palette between the provided palette and the transparent palette,
 * @param sub Only draw a part of the sprite.
 */
void AddSortableSpriteToDraw(SpriteID image, PaletteID pal, int x, int y, int z, const SpriteBounds &bounds, bool transparent, const SubSprite *sub, int visual_top_padding)
{
	int32_t left, right, top, bottom;

	assert((image & SPRITE_MASK) < MAX_SPRITES);

	/* Move to bounding box. */
	x += bounds.origin.x;
	y += bounds.origin.y;
	z += bounds.origin.z;

	/* make the sprites transparent with the right palette */
	if (transparent) {
		SetBit(image, PALETTE_MODIFIER_TRANSPARENT);
		pal = PALETTE_TO_TRANSPARENT;
	}

	if (_vd.combine_sprites == SpriteCombineMode::Active) {
		AddCombinedSprite(image, pal, x + bounds.offset.x, y + bounds.offset.y, z + bounds.offset.z, sub);
		return;
	}

	_vd.last_child = LAST_CHILD_NONE;

	Point pt = RemapCoords(x + bounds.offset.x, y + bounds.offset.y, z + bounds.offset.z);
	int tmp_left, tmp_top, tmp_x = pt.x, tmp_y = pt.y;

	/* Compute screen extents of sprite */
	if (image == SPR_EMPTY_BOUNDING_BOX) {
		left = tmp_left = RemapCoords(x + bounds.extent.x, y, z).x;
		right           = RemapCoords(x, y + bounds.extent.y, z).x + 1;
		top  = tmp_top  = RemapCoords(x, y, z + bounds.extent.z).y - visual_top_padding;
		bottom          = RemapCoords(x + bounds.extent.x, y + bounds.extent.y, z).y + 1;
	} else {
		const Sprite *spr = GetSprite(image & SPRITE_MASK, SpriteType::Normal);
		left = tmp_left = (pt.x += spr->x_offs);
		right           = (pt.x +  spr->width );
		top  = tmp_top  = (pt.y += spr->y_offs);
		bottom          = (pt.y +  spr->height);
	}

	if (_draw_bounding_boxes && (image != SPR_EMPTY_BOUNDING_BOX)) {
		/* Compute maximal extents of sprite and its bounding box */
		left   = std::min(left  , RemapCoords(x + bounds.extent.x, y, z).x);
		right  = std::max(right , RemapCoords(x, y + bounds.extent.y, z).x + 1);
		top    = std::min(top   , RemapCoords(x, y, z + bounds.extent.z).y);
		bottom = std::max(bottom, RemapCoords(x + bounds.extent.x, y + bounds.extent.y, z).y + 1);
	}

	/* Do not add the sprite to the viewport, if it is outside */
	if (left   >= _vd.dpi.left + _vd.dpi.width ||
	    right  <= _vd.dpi.left                 ||
	    top    >= _vd.dpi.top + _vd.dpi.height ||
	    bottom <= _vd.dpi.top) {
		return;
	}

	ParentSpriteToDraw &ps = _vd.parent_sprites_to_draw.emplace_back();
	ps.x = tmp_x;
	ps.y = tmp_y;

	ps.left = tmp_left;
	ps.top  = tmp_top;

	ps.image = image;
	ps.pal = pal;
	ps.sub = sub;
	ps.xmin = x;
	ps.xmax = x + bounds.extent.x - 1;

	ps.ymin = y;
	ps.ymax = y + bounds.extent.y - 1;

	ps.zmin = z;
	ps.zmax = z + bounds.extent.z - 1;

	ps.first_child = LAST_CHILD_NONE;

	_vd.last_child = LAST_CHILD_PARENT;

	if (_vd.combine_sprites == SpriteCombineMode::Pending) _vd.combine_sprites = SpriteCombineMode::Active;
}

bool AddIsometricModel(int x, int y, int z, const SpriteBounds &bounds, bool tree, uint8_t material)
{
	return AddIsometricAsset(x, y, z, bounds, tree ? IsometricAssetKind::Tree : IsometricAssetKind::House, material);
}

bool AddIsometricAsset(int x, int y, int z, const SpriteBounds &bounds, IsometricAssetKind kind, uint8_t material, uint8_t direction)
{
	if (!IsometricMeshEnabled() || _vd.combine_sprites != SpriteCombineMode::None || bounds.extent.x == 0 || bounds.extent.y == 0 || bounds.extent.z == 0) return false;
	if(kind==IsometricAssetKind::StreetLamp && IsometricNightLightsEnabled())_vd.isometric_lamps.push_back({x+bounds.origin.x,y+bounds.origin.y,z+bounds.origin.z});
	const size_t caster_index=_vd.isometric_casters.size();
	/* Moving casters need a separate expanded vehicle dirty-region path. */
	if ((kind <= IsometricAssetKind::Industry || kind == IsometricAssetKind::DepotWall ||
		(kind==IsometricAssetKind::TerrainRock && bounds.extent.z>=2)) && IsometricShadowsEnabled(_vd.dpi.zoom)) {
		const int sx = x + bounds.origin.x, sy = y + bounds.origin.y, sz = z + bounds.origin.z;
		IsometricCasterShape shape=kind==IsometricAssetKind::TerrainRock?IsometricCasterShape::Rock:IsometricCasterShape::Box;
		if(kind==IsometricAssetKind::Tree)shape=material%3==0?IsometricCasterShape::Conifer:IsometricCasterShape::Broadleaf;
		if(kind==IsometricAssetKind::House && bounds.extent.z>=8 && bounds.extent.z<=24 &&
			bounds.extent.x>=5 && bounds.extent.y>=5 && material%4!=0)shape=IsometricCasterShape::PitchedRoof;
		_vd.isometric_casters.push_back({sx, sy, sz, sx + bounds.extent.x, sy + bounds.extent.y, sz + bounds.extent.z,shape});
	}
	const int anchor = IsometricModelAnchor(kind,z,z+bounds.origin.z);
	const int extra = IsometricExtraHeight(z+bounds.origin.z+bounds.extent.z,anchor);
	const size_t index = _vd.parent_sprites_to_draw.size();
	AddSortableSpriteToDraw(SPR_EMPTY_BOUNDING_BOX, PAL_NONE, x, y, z, bounds,false,nullptr,extra*ZOOM_BASE);
	if (_vd.parent_sprites_to_draw.size() != index) {
		_vd.isometric_models.push_back({index,kind,material,direction,anchor});
		if(_vd.isometric_casters.size()>caster_index)_vd.isometric_casters[caster_index].parent_index=index;
	}
	/* A clipped model is also handled: do not enqueue its fallback sprite. */
	return true;
}

/** Native depot ground remains visible through a three-sided shed. Each
 * part has its own sorting bounds, so the roof can occlude entering vehicles. */
bool AddIsometricDepot(const TileInfo *ti, bool along_x, bool entrance_low)
{
	if (!IsometricMeshEnabled() || _vd.combine_sprites != SpriteCombineMode::None || ti->tileh != SLOPE_FLAT) return false;
	auto part = [&](int x,int y,int z,int w,int d,int h,IsometricAssetKind kind) {
		SpriteBounds bounds{{static_cast<int8_t>(x),static_cast<int8_t>(y),static_cast<int8_t>(z)},
			{static_cast<uint8_t>(w),static_cast<uint8_t>(d),static_cast<uint8_t>(h)},{}};
		AddIsometricAsset(ti->x,ti->y,ti->z,bounds,kind);
	};
	if (along_x) {
		part(0,1,0,16,2,8,IsometricAssetKind::DepotWall);
		part(0,13,0,16,2,8,IsometricAssetKind::DepotWall);
		part(entrance_low?14:0,3,0,2,10,8,IsometricAssetKind::DepotWall);
	} else {
		part(1,0,0,2,16,8,IsometricAssetKind::DepotWall);
		part(13,0,0,2,16,8,IsometricAssetKind::DepotWall);
		part(3,entrance_low?14:0,0,10,2,8,IsometricAssetKind::DepotWall);
	}
	part(0,0,8,16,16,3,IsometricAssetKind::DepotRoof);
	return true;
}

/**
 * Starts a block of sprites, which are "combined" into a single bounding box.
 *
 * Subsequent calls to #AddSortableSpriteToDraw will be drawn into the same bounding box.
 * That is: The first sprite that is not clipped by the viewport defines the bounding box, and
 * the following sprites will be child sprites to that one.
 *
 * That implies:
 *  - The drawing order is definite. No other sprites will be sorted between those of the block.
 *  - You have to provide a valid bounding box for all sprites,
 *    as you won't know which one is the first non-clipped one.
 *    Preferable you use the same bounding box for all.
 *  - You cannot use #AddChildSpriteScreen inside the block, as its result will be indefinite.
 *
 * The block is terminated by #EndSpriteCombine.
 *
 * You cannot nest "combined" blocks.
 */
void StartSpriteCombine()
{
	assert(_vd.combine_sprites == SpriteCombineMode::None);
	_vd.combine_sprites = SpriteCombineMode::Pending;
}

/**
 * Terminates a block of sprites started by #StartSpriteCombine.
 * Take a look there for details.
 */
void EndSpriteCombine()
{
	assert(_vd.combine_sprites != SpriteCombineMode::None);
	_vd.combine_sprites = SpriteCombineMode::None;
}

/**
 * Check if the parameter "check" is inside the interval between
 * begin and end, including both begin and end.
 * @note Whether \c begin or \c end is the biggest does not matter.
 *       This method will account for that.
 * @param begin The begin of the interval.
 * @param end   The end of the interval.
 * @param check The value to check.
 * @return \c true iff check is between begin and end, including both begin and end.
 */
static bool IsInRangeInclusive(int begin, int end, int check)
{
	if (begin > end) std::swap(begin, end);
	return begin <= check && check <= end;
}

/**
 * Checks whether a point is inside the selected a diagonal rectangle given by _thd.size and _thd.pos
 * @param x The x coordinate of the point to be checked.
 * @param y The y coordinate of the point to be checked.
 * @return True if the point is inside the rectangle, else false.
 */
bool IsInsideRotatedRectangle(int x, int y)
{
	int dist_a = (_thd.size.x + _thd.size.y);      // Rotated coordinate system for selected rectangle.
	int dist_b = (_thd.size.x - _thd.size.y);      // We don't have to divide by 2. It's all relative!
	int a = ((x - _thd.pos.x) + (y - _thd.pos.y)); // Rotated coordinate system for the point under scrutiny.
	int b = ((x - _thd.pos.x) - (y - _thd.pos.y));

	/* Check if a and b are between 0 and dist_a or dist_b respectively. */
	return IsInRangeInclusive(dist_a, 0, a) && IsInRangeInclusive(dist_b, 0, b);
}

/**
 * Add a child sprite to a parent sprite.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param x sprite x-offset (screen coordinates) relative to parent sprite.
 * @param y sprite y-offset (screen coordinates) relative to parent sprite.
 * @param transparent if true, switch the palette between the provided palette and the transparent palette,
 * @param sub Only draw a part of the sprite.
 * @param scale if true, scale offsets to base zoom level.
 * @param relative if true, draw sprite relative to parent sprite offsets.
 */
void AddChildSpriteScreen(SpriteID image, PaletteID pal, int x, int y, bool transparent, const SubSprite *sub, bool scale, bool relative)
{
	assert((image & SPRITE_MASK) < MAX_SPRITES);

	/* If the ParentSprite was clipped by the viewport bounds, do not draw the ChildSprites either */
	if (_vd.last_child == LAST_CHILD_NONE) return;

	/* make the sprites transparent with the right palette */
	if (transparent) {
		SetBit(image, PALETTE_MODIFIER_TRANSPARENT);
		pal = PALETTE_TO_TRANSPARENT;
	}

	int32_t child_id = static_cast<int32_t>(_vd.child_screen_sprites_to_draw.size());
	if (_vd.last_child != LAST_CHILD_PARENT) {
		_vd.child_screen_sprites_to_draw[_vd.last_child].next = child_id;
	} else {
		_vd.parent_sprites_to_draw.back().first_child = child_id;
	}

	ChildScreenSpriteToDraw &cs = _vd.child_screen_sprites_to_draw.emplace_back();
	cs.image = image;
	cs.pal = pal;
	cs.sub = sub;
	cs.x = scale ? x * ZOOM_BASE : x;
	cs.y = scale ? y * ZOOM_BASE : y;
	cs.relative = relative;
	cs.next = LAST_CHILD_NONE;

	/* Append the sprite to the active ChildSprite list.
	 * If the active ParentSprite is a foundation, update last_foundation_child as well.
	 * Note: ChildSprites of foundations are NOT sequential in the vector, as selection sprites are added at last. */
	if (_vd.last_foundation_child[FoundationPart::Normal] == _vd.last_child) _vd.last_foundation_child[FoundationPart::Normal] = child_id;
	if (_vd.last_foundation_child[FoundationPart::Halftile] == _vd.last_child) _vd.last_foundation_child[FoundationPart::Halftile] = child_id;
	_vd.last_child = child_id;
}

/**
 * Add a string to draw to a viewport.
 * @param x Left position of string.
 * @param y Top position of string.
 * @param colour Colour of string.
 * @param flags ViewportStringFlags to control the string's appearance.
 * @param width Width of the string.
 * @returns Reference to raw string which should be filled in by the caller.
 */
static std::string &AddStringToDraw(int x, int y, Colours colour, ViewportStringFlags flags, uint16_t width)
{
	assert(width != 0);
	StringSpriteToDraw &ss = _vd.string_sprites_to_draw.emplace_back();
	ss.colour = colour;
	ss.flags = flags;
	ss.x = x;
	ss.y = y;
	ss.width = width;

	return ss.string;
}


/**
 * Draws sprites between ground sprite and everything above.
 *
 * The sprite is either drawn as TileSprite or as ChildSprite of the active foundation.
 *
 * @param image the image to draw.
 * @param pal the provided palette.
 * @param ti TileInfo Tile that is being drawn
 * @param z_offset Z offset relative to the groundsprite. Only used for the sprite position, not for sprite sorting.
 * @param foundation_part Foundation part the sprite belongs to.
 * @param extra_offs_x Pixel X offset for the sprite position.
 * @param extra_offs_y Pixel Y offset for the sprite position.
 */
static void DrawSelectionSprite(SpriteID image, PaletteID pal, const TileInfo *ti, int z_offset, FoundationPart foundation_part, int extra_offs_x = 0, int extra_offs_y = 0)
{
	if (_vd.foundation[foundation_part] == -1) {
		/* draw on real ground */
		AddTileSpriteToDraw(image, pal, ti->x, ti->y, ti->z + z_offset, nullptr, extra_offs_x, extra_offs_y);
	} else {
		/* draw on top of foundation */
		AddChildSpriteToFoundation(image, pal, nullptr, foundation_part, extra_offs_x, extra_offs_y - z_offset * ZOOM_BASE);
	}
}

/**
 * Draws a selection rectangle on a tile.
 *
 * @param ti TileInfo Tile that is being drawn
 * @param pal Palette to apply.
 */
static void DrawTileSelectionRect(const TileInfo *ti, PaletteID pal)
{
	if (!IsValidTile(ti->tile)) return;

	SpriteID sel;
	if (IsHalftileSlope(ti->tileh)) {
		Corner halftile_corner = GetHalftileSlopeCorner(ti->tileh);
		SpriteID sel2 = SPR_HALFTILE_SELECTION_FLAT + to_underlying(halftile_corner);
		DrawSelectionSprite(sel2, pal, ti, 7 + TILE_HEIGHT, FoundationPart::Halftile);

		Corner opposite_corner = OppositeCorner(halftile_corner);
		if (IsSteepSlope(ti->tileh)) {
			sel = SPR_HALFTILE_SELECTION_DOWN;
		} else {
			sel = ((ti->tileh & SlopeWithOneCornerRaised(opposite_corner)) != 0 ? SPR_HALFTILE_SELECTION_UP : SPR_HALFTILE_SELECTION_FLAT);
		}
		sel += to_underlying(opposite_corner);
	} else {
		sel = SPR_SELECT_TILE + SlopeToSpriteOffset(ti->tileh);
	}
	DrawSelectionSprite(sel, pal, ti, 7, FoundationPart::Normal);
}

static bool IsPartOfAutoLine(int px, int py)
{
	px -= _thd.selstart.x;
	py -= _thd.selstart.y;

	if ((_thd.drawstyle & HT_DRAG_MASK) != HT_LINE) return false;

	switch (_thd.drawstyle & HT_DIR_MASK) {
		case HT_DIR_X:  return py == 0; // x direction
		case HT_DIR_Y:  return px == 0; // y direction
		case HT_DIR_HU: return px == -py || px == -py - 16; // horizontal upper
		case HT_DIR_HL: return px == -py || px == -py + 16; // horizontal lower
		case HT_DIR_VL: return px == py || px == py + 16; // vertical left
		case HT_DIR_VR: return px == py || px == py - 16; // vertical right
		default:
			NOT_REACHED();
	}
}

/* [direction][side] */
static const HighLightStyle _autorail_type[6][2] = {
	{ HT_DIR_X,  HT_DIR_X },
	{ HT_DIR_Y,  HT_DIR_Y },
	{ HT_DIR_HU, HT_DIR_HL },
	{ HT_DIR_HL, HT_DIR_HU },
	{ HT_DIR_VL, HT_DIR_VR },
	{ HT_DIR_VR, HT_DIR_VL }
};

#include "table/autorail.h"

/**
 * Draws autorail highlights.
 *
 * @param *ti TileInfo Tile that is being drawn
 * @param highlight_style Highlight to draw
 */
static void DrawAutorailSelection(const TileInfo *ti, HighLightStyle highlight_style)
{
	SpriteID image;
	PaletteID pal;

	FoundationPart foundation_part = FoundationPart::Normal;
	Slope slope = RemoveHalftileSlope(ti->tileh);
	if (IsHalftileSlope(ti->tileh)) {
		static constexpr CornerIndexArray<HighLightStyle> lower_rail{HT_DIR_VR, HT_DIR_HU, HT_DIR_VL, HT_DIR_HL};
		Corner halftile_corner = GetHalftileSlopeCorner(ti->tileh);
		if ((highlight_style & HT_DIR_MASK) != lower_rail[halftile_corner]) {
			foundation_part = FoundationPart::Halftile;
			/* Here we draw the highlights of the "three-corners-raised"-slope. That looks ok to me. */
			slope = SlopeWithThreeCornersRaised(OppositeCorner(halftile_corner));
		}
	}

	int offset = _autorail_slope_sprite_offsets[slope][highlight_style & HT_DIR_MASK];
	if (offset >= 0) {
		image = SPR_AUTORAIL_BASE + offset;
		pal = PAL_NONE;
	} else {
		image = SPR_AUTORAIL_BASE - offset;
		pal = PALETTE_SEL_TILE_RED;
	}

	DrawSelectionSprite(image, _thd.make_square_red ? PALETTE_SEL_TILE_RED : pal, ti, 7, foundation_part);
}

/** Types of tile highlight. */
enum class TileHighlightType : uint8_t {
	None, ///< No tile highlight.
	White, ///< Indicates a tile which is part of the highlighted station, or a station tile within the highlighted town.
	Blue, ///< Indicates a tile which is in the catchment area of the highlighted station.
	Red, ///< Indicates a house tile which is not in any station catchment area of the highlighted town.
};

const Station *_viewport_highlight_station; ///< Currently selected station for coverage area highlight
const Station *_viewport_highlight_station_rect; ///< Currently selected station for rectangle highlight
const Waypoint *_viewport_highlight_waypoint; ///< Currently selected waypoint for coverage area highlight
const Waypoint *_viewport_highlight_waypoint_rect; ///< Currently selected waypoint for rectangle highlight
const Town *_viewport_highlight_town; ///< Currently selected town for coverage area highlight

/**
 * Get tile highlight type of coverage area for a given tile.
 * @param t Tile that is being drawn
 * @return Tile highlight type to draw
 */
static TileHighlightType GetTileHighlightType(TileIndex t)
{
	if (_viewport_highlight_station != nullptr) {
		if (IsTileType(t, TileType::Station) && GetStationIndex(t) == _viewport_highlight_station->index) return TileHighlightType::White;
		if (_viewport_highlight_station->TileIsInCatchment(t)) return TileHighlightType::Blue;
	}

	if (_viewport_highlight_station_rect != nullptr) {
		if (IsTileType(t, TileType::Station) && GetStationIndex(t) == _viewport_highlight_station_rect->index) return TileHighlightType::White;
		if (_viewport_highlight_station_rect->spread.Contains(t)) return TileHighlightType::Blue;
	}

	if (_viewport_highlight_waypoint != nullptr) {
		if (IsTileType(t, TileType::Station) && GetStationIndex(t) == _viewport_highlight_waypoint->index) return TileHighlightType::Blue;
	}

	if (_viewport_highlight_waypoint_rect != nullptr) {
		if (IsTileType(t, TileType::Station) && GetStationIndex(t) == _viewport_highlight_waypoint_rect->index) return TileHighlightType::White;
		if (_viewport_highlight_waypoint_rect->spread.Contains(t)) return TileHighlightType::Blue;
	}

	if (_viewport_highlight_town != nullptr) {
		if (IsTileType(t, TileType::House)) {
			if (GetTownIndex(t) == _viewport_highlight_town->index) {
				for (const Station *st : _viewport_highlight_town->stations_near) {
					if (st->owner != _current_company) continue;
					if (st->TileIsInCatchment(t)) return TileHighlightType::Blue;
				}
				return TileHighlightType::Red;
			}
		} else if (IsTileType(t, TileType::Station)) {
			for (const Station *st : _viewport_highlight_town->stations_near) {
				if (st->owner != _current_company) continue;
				if (GetStationIndex(t) == st->index) return TileHighlightType::White;
			}
		}
	}

	return TileHighlightType::None;
}

/**
 * Draw tile highlight for coverage area highlight.
 * @param *ti TileInfo Tile that is being drawn
 * @param tht Highlight type to draw.
 */
static void DrawTileHighlightType(const TileInfo *ti, TileHighlightType tht)
{
	switch (tht) {
		default:
		case TileHighlightType::None: break;
		case TileHighlightType::White: DrawTileSelectionRect(ti, PAL_NONE); break;
		case TileHighlightType::Blue: DrawTileSelectionRect(ti, PALETTE_SEL_TILE_BLUE); break;
		case TileHighlightType::Red: DrawTileSelectionRect(ti, PALETTE_SEL_TILE_RED); break;
	}
}

/**
 * Highlights tiles inside local authority of selected towns.
 * @param *ti TileInfo Tile that is being drawn
 */
static void HighlightTownLocalAuthorityTiles(const TileInfo *ti)
{
	/* Going through cases in order of computational time. */

	if (_town_local_authority_kdtree.Count() == 0) return;

	/* Tile belongs to town regardless of distance from town. */
	if (GetTileType(ti->tile) == TileType::House) {
		if (!Town::GetByTile(ti->tile)->show_zone) return;

		DrawTileSelectionRect(ti, PALETTE_CRASH);
		return;
	}

	/* If the closest town in the highlighted list is far, we can stop searching. */
	TownID tid = _town_local_authority_kdtree.FindNearest(TileX(ti->tile), TileY(ti->tile));
	Town *closest_highlighted_town = Town::Get(tid);

	if (DistanceManhattan(ti->tile, closest_highlighted_town->xy) >= _settings_game.economy.dist_local_authority) return;

	/* Tile is inside of the local autrhority distance of a highlighted town,
	   but it is possible that a non-highlighted town is even closer. */
	Town *closest_town = ClosestTownFromTile(ti->tile, _settings_game.economy.dist_local_authority);

	if (closest_town->show_zone) {
		DrawTileSelectionRect(ti, PALETTE_CRASH);
	}

}

/**
 * Checks if the specified tile is selected and if so draws selection using correct selectionstyle.
 * @param *ti TileInfo Tile that is being drawn
 */
static void DrawTileSelection(const TileInfo *ti)
{
	/* Highlight tiles inside local authority of selected towns. */
	HighlightTownLocalAuthorityTiles(ti);

	/* Draw a red error square? */
	bool is_redsq = _thd.redsq == ti->tile;
	if (is_redsq) DrawTileSelectionRect(ti, PALETTE_TILE_RED_PULSATING);

	TileHighlightType tht = GetTileHighlightType(ti->tile);
	DrawTileHighlightType(ti, tht);

	/* No tile selection active? */
	if ((_thd.drawstyle & HT_DRAG_MASK) == HT_NONE) return;

	if (_thd.diagonal) { // We're drawing a 45 degrees rotated (diagonal) rectangle
		if (IsInsideRotatedRectangle((int)ti->x, (int)ti->y)) goto draw_inner;
		return;
	}

	/* Inside the inner area? */
	if (IsInsideBS(ti->x, _thd.pos.x, _thd.size.x) &&
			IsInsideBS(ti->y, _thd.pos.y, _thd.size.y)) {
draw_inner:
		if (_thd.drawstyle & HT_RECT) {
			if (!is_redsq) DrawTileSelectionRect(ti, _thd.make_square_red ? PALETTE_SEL_TILE_RED : PAL_NONE);
		} else if (_thd.drawstyle & HT_POINT) {
			/* Figure out the Z coordinate for the single dot. */
			int z = 0;
			FoundationPart foundation_part = FoundationPart::Normal;
			if (ti->tileh & SLOPE_N) {
				z += TILE_HEIGHT;
				if (RemoveHalftileSlope(ti->tileh) == SLOPE_STEEP_N) z += TILE_HEIGHT;
			}
			if (IsHalftileSlope(ti->tileh)) {
				Corner halftile_corner = GetHalftileSlopeCorner(ti->tileh);
				if ((halftile_corner == Corner::W) || (halftile_corner == Corner::E)) z += TILE_HEIGHT;
				if (halftile_corner != Corner::S) {
					foundation_part = FoundationPart::Halftile;
					if (IsSteepSlope(ti->tileh)) z -= TILE_HEIGHT;
				}
			}
			DrawSelectionSprite(SPR_DOT, PAL_NONE, ti, z, foundation_part);
		} else if (_thd.drawstyle & HT_RAIL) {
			/* autorail highlight piece under cursor */
			HighLightStyle type = _thd.drawstyle & HT_DIR_MASK;
			assert(type < HT_DIR_END);
			DrawAutorailSelection(ti, _autorail_type[type][0]);
		} else if (IsPartOfAutoLine(ti->x, ti->y)) {
			/* autorail highlighting long line */
			HighLightStyle dir = _thd.drawstyle & HT_DIR_MASK;
			uint side;

			if (dir == HT_DIR_X || dir == HT_DIR_Y) {
				side = 0;
			} else {
				TileIndex start = TileVirtXY(_thd.selstart.x, _thd.selstart.y);
				side = Delta(Delta(TileX(start), TileX(ti->tile)), Delta(TileY(start), TileY(ti->tile)));
			}

			DrawAutorailSelection(ti, _autorail_type[dir][side]);
		}
		return;
	}

	/* Check if it's inside the outer area? */
	if (!is_redsq && (tht == TileHighlightType::None || tht == TileHighlightType::Red) && _thd.outersize.x > 0 &&
			IsInsideBS(ti->x, _thd.pos.x + _thd.offs.x, _thd.size.x + _thd.outersize.x) &&
			IsInsideBS(ti->y, _thd.pos.y + _thd.offs.y, _thd.size.y + _thd.outersize.y)) {
		/* Draw a blue rect. */
		DrawTileSelectionRect(ti, PALETTE_SEL_TILE_BLUE);
		return;
	}
}

/**
 * Returns the y coordinate in the viewport coordinate system where the given
 * tile is painted.
 * @param tile Any tile.
 * @return The viewport y coordinate where the tile is painted.
 */
static int GetViewportY(Point tile)
{
	/* Each increment in X or Y direction moves down by half a tile, i.e. TILE_PIXELS / 2. */
	return (tile.y * (int)(TILE_PIXELS / 2) + tile.x * (int)(TILE_PIXELS / 2) - TilePixelHeightOutsideMap(tile.x, tile.y)) << ZOOM_BASE_SHIFT;
}

/**
 * Add the landscape to the viewport, i.e. all ground tiles and buildings.
 */
static void ViewportAddLandscape()
{
	assert(_vd.dpi.top <= _vd.dpi.top + _vd.dpi.height);
	assert(_vd.dpi.left <= _vd.dpi.left + _vd.dpi.width);

	const int shadow_pad = IsometricShadowsEnabled(_vd.dpi.zoom) || (IsometricMeshEnabled() && IsometricNightLightsEnabled()) ? SHADOW_PADDING : 0;
	Point upper_left = InverseRemapCoords(_vd.dpi.left - shadow_pad, _vd.dpi.top - shadow_pad);
	Point upper_right = InverseRemapCoords(_vd.dpi.left + _vd.dpi.width + shadow_pad, _vd.dpi.top - shadow_pad);

	/* Transformations between tile coordinates and viewport rows/columns: See vp_column_row
	 *   column = y - x
	 *   row    = x + y
	 *   x      = (row - column) / 2
	 *   y      = (row + column) / 2
	 * Note: (row, columns) pairs are only valid, if they are both even or both odd.
	 */

	/* Columns overlap with neighbouring columns by a half tile.
	 *  - Left column is column of upper_left (rounded down) and one column to the left.
	 *  - Right column is column of upper_right (rounded up) and one column to the right.
	 * Note: Integer-division does not round down for negative numbers, so ensure rounding with another increment/decrement.
	 */
	int left_column = (upper_left.y - upper_left.x) / (int)TILE_SIZE - 2;
	int right_column = (upper_right.y - upper_right.x) / (int)TILE_SIZE + 2;

	int potential_bridge_height = ZOOM_BASE * TILE_HEIGHT * _settings_game.construction.max_bridge_height + shadow_pad;
	const int visible_building_extent = MAX_TILE_EXTENT_TOP + IsometricDepthPadding();

	/* Rows overlap with neighbouring rows by a half tile.
	 * The first row that could possibly be visible is the row above upper_left (if it is at height 0).
	 * Due to integer-division not rounding down for negative numbers, we need another decrement.
	 */
	int row = (upper_left.x + upper_left.y) / (int)TILE_SIZE - 2;
	bool last_row = false;
	for (; !last_row; row++) {
		last_row = true;
		for (int column = left_column; column <= right_column; column++) {
			/* Valid row/column? */
			if ((row + column) % 2 != 0) continue;

			Point tilecoord;
			tilecoord.x = (row - column) / 2;
			tilecoord.y = (row + column) / 2;
			assert(column == tilecoord.y - tilecoord.x);
			assert(row == tilecoord.y + tilecoord.x);

			TileType tile_type;
			_cur_ti.x = tilecoord.x * TILE_SIZE;
			_cur_ti.y = tilecoord.y * TILE_SIZE;

			if (IsInsideBS(tilecoord.x, 0, Map::SizeX()) && IsInsideBS(tilecoord.y, 0, Map::SizeY())) {
				/* This includes the south border at Map::MaxX / Map::MaxY. When terraforming we still draw tile selections there. */
				_cur_ti.tile = TileXY(tilecoord.x, tilecoord.y);
				tile_type = GetTileType(_cur_ti.tile);
			} else {
				_cur_ti.tile = INVALID_TILE;
				tile_type = TileType::Void;
			}

			if (tile_type != TileType::Void) {
				/* We are inside the map => paint landscape. */
				std::tie(_cur_ti.tileh, _cur_ti.z) = GetTilePixelSlope(_cur_ti.tile);
			} else {
				/* We are outside the map => paint black. */
				std::tie(_cur_ti.tileh, _cur_ti.z) = GetTilePixelSlopeOutsideMap(tilecoord.x, tilecoord.y);
			}

			int viewport_y = GetViewportY(tilecoord);

			if (viewport_y + MAX_TILE_EXTENT_BOTTOM + shadow_pad < _vd.dpi.top) {
				/* The tile in this column is not visible yet.
				 * Tiles in other columns may be visible, but we need more rows in any case. */
				last_row = false;
				continue;
			}

			int min_visible_height = viewport_y - (_vd.dpi.top + _vd.dpi.height + shadow_pad);
			bool tile_visible = min_visible_height <= 0;

			if (tile_type != TileType::Void) {
				/* Is tile with buildings visible? */
				if (min_visible_height < visible_building_extent) tile_visible = true;

				if (IsBridgeAbove(_cur_ti.tile)) {
					/* Is the bridge visible? */
					TileIndex bridge_tile = GetNorthernBridgeEnd(_cur_ti.tile);
					int bridge_height = ZOOM_BASE * (GetBridgePixelHeight(bridge_tile) - TilePixelHeight(_cur_ti.tile));
					if (min_visible_height < bridge_height + visible_building_extent) tile_visible = true;
				}

				/* Would a higher bridge on a more southern tile be visible?
				 * If yes, we need to loop over more rows to possibly find one. */
				if (min_visible_height < potential_bridge_height + visible_building_extent) last_row = false;
			} else {
				/* Outside of map. If we are on the north border of the map, there may still be a bridge visible,
				 * so we need to loop over more rows to possibly find one. */
				if ((tilecoord.x <= 0 || tilecoord.y <= 0) && min_visible_height < potential_bridge_height + visible_building_extent) last_row = false;
			}

			if (tile_visible) {
				last_row = false;
				_vd.foundation_part = FoundationPart::None;
				_vd.foundation[FoundationPart::Normal] = -1;
				_vd.foundation[FoundationPart::Halftile] = -1;
				_vd.last_foundation_child[FoundationPart::Normal] = LAST_CHILD_NONE;
				_vd.last_foundation_child[FoundationPart::Halftile] = LAST_CHILD_NONE;

				_tile_type_procs[tile_type]->draw_tile_proc(&_cur_ti);
				if (_cur_ti.tile != INVALID_TILE) DrawTileSelection(&_cur_ti);
			}
		}
	}
}

/**
 * Add a string to draw in the current viewport.
 * @param dpi current viewport area
 * @param sign sign position and dimension
 * @param flags ViewportStringFlags to control the string's appearance.
 * @param colour colour of the sign background; or Colours::Invalid if transparent
 * @returns Pointer to std::string to filled with sign, or nullptr if string would be outside the viewport bounds.
 */
std::string *ViewportAddString(const DrawPixelInfo *dpi, const ViewportSign *sign, ViewportStringFlags flags, Colours colour)
{
	int left   = dpi->left;
	int top    = dpi->top;
	int right  = left + dpi->width;
	int bottom = top + dpi->height;

	bool small = flags.Test(ViewportStringFlag::Small);
	int sign_height     = ScaleByZoom(WidgetDimensions::scaled.fullbevel.top + GetCharacterHeight(small ? FontSize::Small : FontSize::Normal) + WidgetDimensions::scaled.fullbevel.bottom, dpi->zoom);
	int sign_half_width = ScaleByZoom((small ? sign->width_small : sign->width_normal) / 2, dpi->zoom);

	if (bottom < sign->top ||
			top   > sign->top + sign_height ||
			right < sign->center - sign_half_width ||
			left  > sign->center + sign_half_width) {
		return nullptr;
	}

	return &AddStringToDraw(sign->center - sign_half_width, sign->top, colour, flags, small ? sign->width_small : sign->width_normal);
}

static Rect ExpandRectWithViewportSignMargins(Rect r, ZoomLevel zoom)
{
	const int fh = std::max(GetCharacterHeight(FontSize::Normal), GetCharacterHeight(FontSize::Small));
	const int max_tw = _viewport_sign_maxwidth / 2 + 1;
	const int expand_y = ScaleByZoom(WidgetDimensions::scaled.fullbevel.top + fh + WidgetDimensions::scaled.fullbevel.bottom, zoom);
	const int expand_x = ScaleByZoom(WidgetDimensions::scaled.fullbevel.left + max_tw + WidgetDimensions::scaled.fullbevel.right, zoom);

	r.left -= expand_x;
	r.right += expand_x;
	r.top -= expand_y;
	r.bottom += expand_y;

	return r;
}

/**
 * Add town strings to a viewport.
 * @param dpi Current viewport area.
 * @param towns List of towns to add.
 * @param small Add small versions of strings.
 */
static void ViewportAddTownStrings(DrawPixelInfo *dpi, const std::vector<const Town *> &towns, bool small)
{
	ViewportStringFlags flags{};
	if (small) flags.Set({ViewportStringFlag::Small, ViewportStringFlag::Shadow});

	StringID stringid_town = !small && _settings_client.gui.population_in_label ? STR_VIEWPORT_TOWN_POP : STR_TOWN_NAME;
	StringID stringid_town_city = stringid_town;
	if (!small) {
		stringid_town_city = _settings_client.gui.population_in_label ? STR_VIEWPORT_TOWN_CITY_POP : STR_VIEWPORT_TOWN_CITY;
	}

	for (const Town *t : towns) {
		std::string *str = ViewportAddString(dpi, &t->cache.sign, flags, Colours::Invalid);
		if (str == nullptr) continue;

		if (t->larger_town) {
			*str = GetString(stringid_town_city, t->index, t->cache.population);
		} else {
			*str = GetString(stringid_town, t->index, t->cache.population);
		}
	}
}

/**
 * Add sign strings to a viewport.
 * @param dpi Current viewport area.
 * @param signs List of signs to add.
 * @param small Add small versions of strings.
 */
static void ViewportAddSignStrings(DrawPixelInfo *dpi, const std::vector<const Sign *> &signs, bool small)
{
	ViewportStringFlags flags{};
	if (small) flags.Set(ViewportStringFlag::Small);

	/* Signs placed by a game script don't have a frame. */
	ViewportStringFlags deity_flags{ flags };
	deity_flags.Set(ViewportStringFlag::TextColour);

	flags.Set(IsTransparencySet(TransparencyOption::Signs) ? ViewportStringFlag::TransparentRect : ViewportStringFlag::ColourRect);

	for (const Sign *si : signs) {
		/* Workaround to make sure white is actually white. The string drawing logic changes all
		 * colours that are not Colours::Invalid slightly, turning white into a light gray. */
		const Colours deity_colour = si->text_colour == Colours::White ? Colours::Invalid : si->text_colour;

		std::string *str = ViewportAddString(dpi, &si->sign, (si->owner == OWNER_DEITY) ? deity_flags : flags,
			(si->owner == OWNER_NONE) ? Colours::Grey : (si->owner == OWNER_DEITY ? deity_colour : _company_colours[si->owner]));
		if (str == nullptr) continue;

		*str = GetString(STR_SIGN_NAME, si->index);
	}
}

/**
 * Add station strings to a viewport.
 * @param dpi Current viewport area.
 * @param stations List of stations to add.
 * @param small Add small versions of strings.
 */
static void ViewportAddStationStrings(DrawPixelInfo *dpi, const std::vector<const BaseStation *> &stations, bool small)
{
	/* Transparent station signs have colour text instead of a colour panel. */
	ViewportStringFlags flags{IsTransparencySet(TransparencyOption::Signs) ? ViewportStringFlag::TextColour : ViewportStringFlag::ColourRect};
	if (small) flags.Set(ViewportStringFlag::Small);

	for (const BaseStation *st : stations) {
		std::string *str = ViewportAddString(dpi, &st->sign, flags, (st->owner == OWNER_NONE || !st->IsInUse()) ? Colours::Grey : _company_colours[st->owner]);
		if (str == nullptr) continue;

		if (Station::IsExpected(st)) { /* Station */
			*str = GetString(small ? STR_STATION_NAME : STR_VIEWPORT_STATION, st->index, st->facilities);
		} else { /* Waypoint */
			*str = GetString(STR_WAYPOINT_NAME, st->index);
		}
	}
}

static void ViewportAddKdtreeSigns(DrawPixelInfo *dpi)
{
	Rect search_rect{ dpi->left, dpi->top, dpi->left + dpi->width, dpi->top + dpi->height };
	search_rect = ExpandRectWithViewportSignMargins(search_rect, dpi->zoom);

	bool show_stations = _display_opt.Test(DisplayOption::ShowStationNames) && _game_mode != GameMode::Menu;
	bool show_waypoints = _display_opt.Test(DisplayOption::ShowWaypointNames) && _game_mode != GameMode::Menu;
	bool show_towns = _display_opt.Test(DisplayOption::ShowTownNames) && _game_mode != GameMode::Menu;
	bool show_signs = _display_opt.Test(DisplayOption::ShowSigns) && !IsInvisibilitySet(TransparencyOption::Signs);
	bool show_competitors = _display_opt.Test(DisplayOption::ShowCompetitorSigns);

	/* Collect all the items first and draw afterwards, to ensure layering */
	std::vector<const BaseStation *> stations;
	std::vector<const Town *> towns;
	std::vector<const Sign *> signs;

	_viewport_sign_kdtree.FindContained(search_rect.left, search_rect.top, search_rect.right, search_rect.bottom, [&](const ViewportSignKdtreeItem & item) {
		switch (item.type) {
			case ViewportSignKdtreeItem::VKI_STATION: {
				if (!show_stations) break;
				const BaseStation *st = BaseStation::Get(std::get<StationID>(item.id));

				/* If no facilities are present the station is a ghost station. */
				StationFacilities facilities = st->facilities;
				if (facilities.None()) facilities = STATION_FACILITY_GHOST;

				if (!facilities.Any(_facility_display_opt)) break;

				/* Don't draw if station is owned by another company and competitor station names are hidden. Stations owned by none are never ignored. */
				if (!show_competitors && _local_company != st->owner && st->owner != OWNER_NONE) break;

				stations.push_back(st);
				break;
			}

			case ViewportSignKdtreeItem::VKI_WAYPOINT: {
				if (!show_waypoints) break;
				const BaseStation *st = BaseStation::Get(std::get<StationID>(item.id));

				/* Don't draw if station is owned by another company and competitor station names are hidden. Stations owned by none are never ignored. */
				if (!show_competitors && _local_company != st->owner && st->owner != OWNER_NONE) break;

				stations.push_back(st);
				break;
			}

			case ViewportSignKdtreeItem::VKI_TOWN:
				if (!show_towns) break;
				towns.push_back(Town::Get(std::get<TownID>(item.id)));
				break;

			case ViewportSignKdtreeItem::VKI_SIGN: {
				if (!show_signs) break;
				const Sign *si = Sign::Get(std::get<SignID>(item.id));

				/* Don't draw if sign is owned by another company and competitor signs should be hidden.
				 * Note: It is intentional that also signs owned by OWNER_NONE are hidden. Bankrupt
				 * companies can leave OWNER_NONE signs after them. */
				if (!show_competitors && _local_company != si->owner && si->owner != OWNER_DEITY) break;

				signs.push_back(si);
				break;
			}

			default:
				NOT_REACHED();
		}
	});

	/* Small versions of signs are used zoom level 4X and higher. */
	bool small = dpi->zoom >= ZoomLevel::Out4x;

	/* Layering order (bottom to top): Town names, signs, stations */
	ViewportAddTownStrings(dpi, towns, small);

	/* Do not draw signs nor station names if they are set invisible */
	if (IsInvisibilitySet(TransparencyOption::Signs)) return;

	ViewportAddSignStrings(dpi, signs, small);
	ViewportAddStationStrings(dpi, stations, small);
}


/**
 * Update the position of the viewport sign.
 * @param center the (preferred) center of the viewport sign
 * @param top    the new top of the sign
 * @param str    the string to show in the sign
 * @param str_small the string to show when zoomed out. If the string is empty then the \a str is used.
 */
void ViewportSign::UpdatePosition(int center, int top, std::string_view str, std::string_view str_small)
{
	if (this->width_normal != 0) this->MarkDirty();

	this->top = top;

	this->width_normal = WidgetDimensions::scaled.fullbevel.left + Align(GetStringBoundingBox(str).width, 2) + WidgetDimensions::scaled.fullbevel.right;
	this->center = center;

	/* zoomed out version */
	if (str_small.empty()) str_small = str;
	this->width_small = WidgetDimensions::scaled.fullbevel.left + Align(GetStringBoundingBox(str_small, FontSize::Small).width, 2) + WidgetDimensions::scaled.fullbevel.right;

	this->MarkDirty();
}

/**
 * Mark the sign dirty in all viewports.
 * @param maxzoom Maximum %ZoomLevel at which the text is visible.
 *
 * @ingroup dirty
 */
void ViewportSign::MarkDirty(ZoomLevel maxzoom) const
{
	EnumIndexArray<Rect, ZoomLevel, ZoomLevel::End> zoomlevels;

	/* We don't know which size will be drawn, so mark the largest area dirty. */
	const uint half_width = std::max(this->width_normal, this->width_small) / 2 + 1;
	const uint height = WidgetDimensions::scaled.fullbevel.top + std::max(GetCharacterHeight(FontSize::Normal), GetCharacterHeight(FontSize::Small)) + WidgetDimensions::scaled.fullbevel.bottom + 1;

	for (ZoomLevel zoom : EnumRange(ZoomLevel::End)) {
		zoomlevels[zoom].left = this->center - ScaleByZoom(half_width, zoom);
		zoomlevels[zoom].top = this->top - ScaleByZoom(1, zoom);
		zoomlevels[zoom].right = this->center + ScaleByZoom(half_width, zoom);
		zoomlevels[zoom].bottom = this->top + ScaleByZoom(height, zoom);
	}

	for (const Window *w : Window::Iterate()) {
		if (w->viewport == nullptr) continue;

		Viewport &vp = *w->viewport;
		if (vp.zoom <= maxzoom) {
			assert(vp.width != 0);
			Rect &zl = zoomlevels[vp.zoom];
			MarkViewportDirty(vp, zl.left, zl.top, zl.right, zl.bottom);
		}
	}
}

/** Project real XYZ vertices into the existing fixed, orthographic game camera. */
using MeshVertex = Coord3D<int>;

using MaterialSurface = IsometricMaterials::Surface;
static constexpr int CPU_MATERIAL_SIDE=16;

/* Recover the surface tangent from UV gradients, rather than assuming the
 * first polygon edge follows U. This matters on vertical walls and slopes. */
template<size_t N>
static IsometricPbr::Vec MeshTangent(const std::array<MeshVertex,N> &p,const std::array<Point,N> &uv,size_t count=N)
{
	using namespace IsometricPbr;
	const Vec a{double(p[1].x-p[0].x),double(p[1].y-p[0].y),double(p[1].z-p[0].z)};
	const Vec b{double(p[count-1].x-p[0].x),double(p[count-1].y-p[0].y),double(p[count-1].z-p[0].z)};
	const double au=uv[1].x-uv[0].x,av=uv[1].y-uv[0].y;
	const double bu=uv[count-1].x-uv[0].x,bv=uv[count-1].y-uv[0].y;
	const double det=au*bv-av*bu;
	return std::abs(det)>1e-9?Normalize((a*bv+b*(-av))*(1.0/det)):Normalize(a);
}

/* Project wall materials along horizontal world axes and height; roofs and
 * horizontal surfaces use XY. Tile-scale repetition avoids stretching a
 * brick pattern over an entire tower or turning its mortar sideways. */
template<size_t N>
static std::array<Point,N> ModelMaterialUV(const std::array<MeshVertex,N> &p)
{
	using namespace IsometricPbr;
	auto edge=[&](size_t i)->Vec{return {double(p[i].x-p[0].x),double(p[i].y-p[0].y),double(p[i].z-p[0].z)};};
	const Vec n=Cross(edge(1),edge(N-1));
	const bool wall=std::abs(n.z)<std::max(std::abs(n.x),std::abs(n.y))*.65;
	const bool xwall=std::abs(n.x)>=std::abs(n.y);
	auto raw=[&](MeshVertex v)->Point {
		if(wall)return xwall?Point{v.y,v.z}:Point{v.x,-v.z};
		return {v.x,v.y};
	};
	Point lo=raw(p[0]);
	for(const auto &v:p) {const auto q=raw(v);lo.x=std::min(lo.x,q.x);lo.y=std::min(lo.y,q.y);}
	std::array<Point,N> uv{};
	for(size_t i=0;i<N;++i) {
		const auto q=raw(p[i]);
		uv[i]={(q.x-lo.x)*CPU_MATERIAL_SIDE/static_cast<int>(TILE_SIZE),(q.y-lo.y)*CPU_MATERIAL_SIDE/static_cast<int>(TILE_SIZE)};
	}
	return uv;
}
using ShadedMaterial = std::array<Colour,CPU_MATERIAL_SIDE*CPU_MATERIAL_SIDE>;

static const auto &GetCpuDetailMaps()
{
	static const auto maps=[] {
		std::array<std::vector<IsometricMaterials::DetailTexel>,IsometricMaterials::DetailMaterialCount> out;
		for(size_t i=0;i<out.size();++i) {
			int side=std::getenv("OPENTTD_TEXTURE_128")!=nullptr?128:64;
			auto tex=IsometricMaterials::BakeDetail(static_cast<MaterialSurface>(i),side);
			for(;side>CPU_MATERIAL_SIDE;side/=2)tex=IsometricMaterials::DownsampleDetail(tex,side);
			out[i]=std::move(tex);
		}
		return out;
	}();
	return maps;
}

/** Cache shaded texels by quantized face basis, material, colour and light phase. */
static const ShadedMaterial &GetShadedMaterial(MaterialSurface surface, uint8_t base, IsometricPbr::Vec normal, IsometricPbr::Vec tangent, bool pbr)
{
	using namespace IsometricPbr;
	static std::unordered_map<uint64_t,ShadedMaterial> cache;
	static int cached_phase = -1;
	const int phase = IsometricLightPhase();
	if (cached_phase != phase || cache.size() >= 2048) {
		cache.clear();
		cached_phase = phase;
	}
	normal = Normalize(normal);
	if (Dot(normal,{1,1,1}) < 0) normal = normal*(-1);
	tangent = Normalize(tangent);
	auto q = [](double v) { return static_cast<uint64_t>(std::clamp<int>(static_cast<int>(std::lround(v*7))+7,0,14)); };
	const Colour base_colour = _cur_palette.palette[base];
	uint64_t key = (static_cast<uint64_t>(surface)<<9) | (static_cast<uint64_t>(pbr)<<8) | base;
	key = (key<<24) | (static_cast<uint64_t>(base_colour.r)<<16) | (static_cast<uint64_t>(base_colour.g)<<8) | base_colour.b;
	for (double component : {normal.x,normal.y,normal.z,tangent.x,tangent.y,tangent.z}) key = (key<<4)|q(component);
	auto [it, inserted] = cache.try_emplace(key);
	if (!inserted) return it->second;
	auto canonical = [&](Vec v) { return Normalize({static_cast<double>(q(v.x))-7,static_cast<double>(q(v.y))-7,static_cast<double>(q(v.z))-7}); };
	normal = canonical(normal);
	tangent = canonical(tangent);
	const double angle = (phase-12)*6.283185307179586/VISUAL_PHASES;
	const Vec light{IsometricSunX(angle),ISOMETRIC_SUN_Y,std::max(0.12,std::sin(angle))};
	const auto &maps = GetCpuDetailMaps()[static_cast<size_t>(surface)];
	constexpr int side=CPU_MATERIAL_SIDE;
	auto byte=[](float value){return static_cast<uint8_t>(std::clamp(std::lround(value),0l,255l));};
	for (int i=0;i<side*side;++i) {
		const int u=(i%side+(surface==MaterialSurface::Water && pbr ? phase*side/48 : 0))%side;
		const int v=(i/side+(surface==MaterialSurface::Water && pbr ? phase*side/24 : 0))%side;
		const auto &t=maps[v*side+u];
		const Rgb albedo{byte(base_colour.r*t.albedo),byte(base_colour.g*t.albedo),byte(base_colour.b*t.albedo)};
		const IsometricMaterials::PbrTexel texel{0,static_cast<int8_t>(std::lround(t.nx*127)),static_cast<int8_t>(std::lround(t.ny*127)),byte(t.roughness*255),byte(t.metallic*255),byte(t.ao*255)};
		static const bool reflection_disabled=std::getenv("OPENTTD_NO_WATER_REFLECTIONS")!=nullptr;
		const Rgb rgb=pbr?IsometricPbr::Shade(albedo,texel,normal,tangent,light,std::sin(angle),surface==MaterialSurface::Water && !reflection_disabled):albedo;
		it->second[i]=Colour(rgb.r,rgb.g,rgb.b);
	}
	return it->second;
}

/** Affine UV rasterization in projected screen space, clipped to the dirty DPI.
 * Native palette blitter handles 8/32/40bpp and associated animation buffers.
 * Runs of identical texels are batched. The solid polygon beneath closes
 * rasterization cracks along shared edges and at terrain/sprite transitions. */
static void DrawTexturedTriangle(std::array<Point, 3> p, std::array<Point, 3> uv,
		uint8_t base, const IsometricMaterials::Texture &texture, const DrawPixelInfo &dp, const ShadedMaterial *pbr)
{
	for (auto &v : p) {
		v.x = (v.x - dp.left) * 2;
		v.y = (v.y - dp.top) * 2;
	}
	auto edge = [](Point a, Point b, int x, int y) -> int64_t {
		return static_cast<int64_t>(b.x - a.x) * (y - a.y) - static_cast<int64_t>(b.y - a.y) * (x - a.x);
	};
	int64_t area = edge(p[0], p[1], p[2].x, p[2].y);
	if (area == 0) return;
	if (area < 0) {
		std::swap(p[1], p[2]);
		std::swap(uv[1], uv[2]);
		area = -area;
	}
	const int x0 = std::max(0, std::min({p[0].x, p[1].x, p[2].x}) / 2);
	const int y0 = std::max(0, std::min({p[0].y, p[1].y, p[2].y}) / 2);
	const int x1 = std::min(dp.width, std::max({p[0].x, p[1].x, p[2].x}) / 2 + 1);
	const int y1 = std::min(dp.height, std::max({p[0].y, p[1].y, p[2].y}) / 2 + 1);
	if (x0 >= x1 || y0 >= y1) return;
	auto *blitter = BlitterFactory::GetCurrentBlitter();
	/* Edge equations are affine: advance by additions instead of
	 * recomputing six integer products for every covered pixel. */
	const int64_t step0=-2ll*(p[2].y-p[1].y),step1=-2ll*(p[0].y-p[2].y),step2=-2ll*(p[1].y-p[0].y);
	const int64_t row0=2ll*(p[2].x-p[1].x),row1=2ll*(p[0].x-p[2].x),row2=2ll*(p[1].x-p[0].x);
	int64_t first0=edge(p[1],p[2],x0*2+1,y0*2+1),first1=edge(p[2],p[0],x0*2+1,y0*2+1),first2=edge(p[0],p[1],x0*2+1,y0*2+1);
	for (int y = y0; y < y1; ++y,first0+=row0,first1+=row1,first2+=row2) {
		int64_t w0=first0,w1=first1,w2=first2;
		int run_x = x0, run_colour = -1;
		auto flush = [&](int end) {
			/* Base-colour spans are already covered by the solid polygon. */
			if (run_colour < 0 || end <= run_x) return;
			void *dst = blitter->MoveTo(dp.dst_ptr,run_x,y);
			if (pbr != nullptr) {
				blitter->DrawMaterialSpan(dst,end-run_x,(*pbr)[run_colour],PixelColour{base});
			} else if (run_colour != base) {
				blitter->DrawRect(dst,end-run_x,1,PixelColour{static_cast<uint8_t>(run_colour)});
			}
		};
		for (int x = x0; x < x1; ++x,w0+=step0,w1+=step1,w2+=step2) {
			int colour = -1;
			if (w0 >= 0 && w1 >= 0 && w2 >= 0) {
				const auto u = static_cast<size_t>(((w0 * uv[0].x + w1 * uv[1].x + w2 * uv[2].x) / area)%CPU_MATERIAL_SIDE);
				const auto v = static_cast<size_t>(((w0 * uv[0].y + w1 * uv[1].y + w2 * uv[2].y) / area)%CPU_MATERIAL_SIDE);
				colour = pbr != nullptr ? static_cast<int>(v*CPU_MATERIAL_SIDE+u) : std::clamp<int>(base + texture[(v/2)*8+u/2], 1, 215);
			}
			if (colour != run_colour) {
				flush(x);
				run_x = x;
				run_colour = colour;
			}
		}
		flush(x1);
	}
}

template <size_t N>
static void DrawMeshFaceCPU(const std::array<MeshVertex, N> &vertices, uint8_t colour, MaterialSurface surface, const std::array<Point,N> &uv)
{
	const ZoomLevel zoom = _cur_dpi->zoom;
	DrawPixelInfo dp = *_cur_dpi;
	dp.left = UnScaleByZoom(dp.left, zoom);
	dp.top = UnScaleByZoom(dp.top, zoom);
	dp.width = UnScaleByZoom(dp.width, zoom);
	dp.height = UnScaleByZoom(dp.height, zoom);
	dp.zoom = ZoomLevel::Min;
	std::array<Point, N> projected{};
	for (size_t i = 0; i < N; ++i) {
		const auto &v = vertices[i];
		const auto p = RemapCoords(v.x, v.y, v.z);
		projected[i] = {UnScaleByZoom(p.x, zoom), UnScaleByZoom(p.y, zoom)};
	}
	AutoRestoreBackup dpi_backup(_cur_dpi, &dp);
	GfxFillPolygon(projected, PixelColour{colour});
	static const bool textures_disabled = std::getenv("OPENTTD_NO_TEXTURES") != nullptr;
	/* Texture LOD: strategic zoom uses solid faces rather than noisy texels. */
	if (textures_disabled || surface == MaterialSurface::Solid || zoom > ZoomLevel::Normal) return;
	const auto &texture = IsometricMaterials::Get(surface);
	static const bool pbr_disabled = std::getenv("OPENTTD_NO_PBR") != nullptr;
	const ShadedMaterial *pbr = nullptr;
	if (BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32) {
		using namespace IsometricPbr;
		auto edge = [&](size_t i) -> Vec { return {double(vertices[i].x-vertices[0].x),double(vertices[i].y-vertices[0].y),double(vertices[i].z-vertices[0].z)}; };
		const Vec normal=Cross(edge(1),edge(N-1));
		const Vec tangent=MeshTangent(vertices,uv);
		pbr = &GetShadedMaterial(surface,colour,normal,tangent,!pbr_disabled);
	}
	if constexpr (N == 4) {
		DrawTexturedTriangle({projected[0], projected[1], projected[2]}, {uv[0],uv[1],uv[2]}, colour, texture, dp, pbr);
		DrawTexturedTriangle({projected[0], projected[2], projected[3]}, {uv[0],uv[2],uv[3]}, colour, texture, dp, pbr);
	} else if constexpr (N == 3) {
		DrawTexturedTriangle({projected[0], projected[1], projected[2]}, {uv[0],uv[1],uv[2]}, colour, texture, dp, pbr);
	}
}

/** Preserve native painter order: every sprite and shadow pass is a barrier.
 * CPU replay is authoritative if hardware initialization or rendering fails. */
struct PendingMeshFace {
	std::array<MeshVertex,4> points{};
	std::array<Point,4> uv{};
	uint8_t count,colour;
	MaterialSurface surface;
	uint32_t group;
	bool model;
};
static bool _mesh_ground_uv=false;
static Point _mesh_uv_origin{};
static int _mesh_depth_anchor=ISOMETRIC_NO_DEPTH_ANCHOR;
static uint32_t _mesh_group=0;
static bool _mesh_in_model=false;
static std::vector<IsometricShadowVertex> *_mesh_shadow_capture=nullptr;
static void DrawIsometricModel(const ParentSpriteToDraw &ps,const IsometricModel &model);
static std::vector<PendingMeshFace> _pending_mesh_faces;
static bool _isometric_gpu_failed=false;

static bool IsometricGpuEnabled()
{
#if defined(_WIN32) && defined(_MSC_VER)
	static const bool disabled=std::getenv("OPENTTD_CPU_MESH")!=nullptr;
	return !disabled && _settings_client.gui.isometric_gpu && !_isometric_gpu_failed && _cur_dpi->zoom<=ZoomLevel::Normal &&
		BlitterFactory::GetCurrentBlitter()->GetScreenDepth()==32;
#else
	return false;
#endif
}

/* Capture detailed mesh faces for visible static models; use closed proxy
 * meshes for offscreen casters whose native parent has been clipped. */
static void PrepareViewportShadowMap()
{
	static const bool disabled=std::getenv("OPENTTD_NO_GPU_SHADOWS")!=nullptr;
	static std::vector<IsometricShadowVertex> vertices;
	vertices.clear();
	const int phase=IsometricLightPhase();
	const double angle=(phase-12)*6.283185307179586/VISUAL_PHASES;
	const IsometricGpuLight light{float(IsometricSunX(angle)),float(ISOMETRIC_SUN_Y),float(std::max(0.12,std::sin(angle))),float(std::sin(angle))};
	if(!disabled && _settings_client.gui.isometric_gpu_shadows && IsometricGpuEnabled() && IsometricShadowsEnabled(_cur_dpi->zoom) && light.sun>.12f) {
		using V=IsometricShadowVertex;
		auto tri=[&](V a,V b,V c){vertices.insert(vertices.end(),{a,b,c});};
		auto quad=[&](V a,V b,V c,V d){tri(a,b,c);tri(a,c,d);};
		auto ring=[&](float x0,float y0,float x1,float y1,float z)->std::array<V,4>{
			return {{{x0,y0,z},{x1,y0,z},{x1,y1,z},{x0,y1,z}}};
		};
		auto sides=[&](const std::array<V,4> &a,const std::array<V,4> &b){
			for(size_t k=0;k<4;++k)quad(a[k],a[(k+1)%4],b[(k+1)%4],b[k]);
		};
		auto cap=[&](const std::array<V,4> &a){quad(a[0],a[1],a[2],a[3]);};
		for(const auto &s:_vd.isometric_casters) {
			if(vertices.size()>299900){vertices.clear();break;}
			if(s.parent_index<_vd.parent_sprites_to_draw.size()) {
				const auto it=std::lower_bound(_vd.isometric_models.begin(),_vd.isometric_models.end(),s.parent_index,
					[](const IsometricModel &m,size_t index){return m.parent_index<index;});
				if(it!=_vd.isometric_models.end() && it->parent_index==s.parent_index) {
					AutoRestoreBackup capture(_mesh_shadow_capture,&vertices);
					AutoRestoreBackup group(_mesh_group);
					DrawIsometricModel(_vd.parent_sprites_to_draw[s.parent_index],*it);
					if(vertices.size()>299900){vertices.clear();break;}
					continue;
				}
			}
			const float x0=float(s.x0),y0=float(s.y0),x1=float(s.x1),y1=float(s.y1),z0=float(s.z0);
			const float z1=float(s.z1+(s.shape==IsometricCasterShape::Rock?0:IsometricExtraHeight(s.z1,s.z0)));
			const float cx=(x0+x1)*.5f,cy=(y0+y1)*.5f,h=z1-z0;
			if(h<=0)continue;
			const auto bottom=ring(x0,y0,x1,y1,z0);
			if(s.shape==IsometricCasterShape::Conifer || s.shape==IsometricCasterShape::Broadleaf) {
				const float crown=z0+h*.34f;
				const auto trunk=ring(cx-1,cy-1,cx+1,cy+1,z0);
				sides(trunk,ring(cx-1,cy-1,cx+1,cy+1,crown));
				const auto low=ring(x0,y0,x1,y1,crown);
				if(s.shape==IsometricCasterShape::Conifer){
					for(size_t k=0;k<4;++k)tri(low[k],low[(k+1)%4],{cx,cy,z1});
					cap(low);
				}else{
					const auto mid=ring(x0,y0,x1,y1,z0+h*.66f);
					const auto top=ring(x0+1,y0+1,x1-1,y1-1,z0+h*.88f);
					sides(low,mid);sides(mid,top);
					for(size_t k=0;k<4;++k)tri(top[k],top[(k+1)%4],{cx,cy,z1});
					cap(low);
				}
			}else if(s.shape==IsometricCasterShape::PitchedRoof){
				const auto eaves=ring(x0,y0,x1,y1,std::max(z0,z1-6));
				sides(bottom,eaves);
				const V a{x0,cy,z1},b{x1,cy,z1};
				quad(eaves[0],eaves[1],b,a);quad(eaves[2],eaves[3],a,b);
				tri(eaves[1],eaves[2],b);tri(eaves[3],eaves[0],a);
			}else if(s.shape==IsometricCasterShape::Rock){
				const auto top=ring(x0+.5f,y0+.5f,x1-.5f,y1-.5f,z1);
				sides(bottom,top);cap(top);
			}else{
				const auto top=ring(x0,y0,x1,y1,z1);
				sides(bottom,top);cap(top);
			}
		}
	}
	/* Empty input explicitly resets a previous viewport's shadow state. */
	PrepareIsometricGpuShadows(vertices,light);
}

static void FlushIsometricGpu()
{
	if (_pending_mesh_faces.empty()) return;
	using Clock=std::chrono::steady_clock;
	static const bool stats=std::getenv("OPENTTD_GPU_STATS")!=nullptr;
	static const bool force=std::getenv("OPENTTD_GPU_FORCE")!=nullptr;
	static const bool textures_disabled=std::getenv("OPENTTD_NO_TEXTURES")!=nullptr;
	static const bool pbr_disabled=std::getenv("OPENTTD_NO_PBR")!=nullptr;
	static uint64_t gpu_batches=0,cpu_batches=0,gpu_faces=0,cpu_faces=0;
	static double gpu_ms=0,cpu_ms=0;
	const auto start=Clock::now();
	const size_t count=_pending_mesh_faces.size();
	bool rendered=false;
	/* Avoid a synchronous readback for small, interleaved sprite runs. */
	if (IsometricGpuEnabled() && (count>=24 || force)) {
		static std::vector<IsometricGpuVertex> vertices;
		vertices.clear();
		vertices.reserve(count*6);
		const ZoomLevel zoom=_cur_dpi->zoom;
		DrawPixelInfo dp=*_cur_dpi;
		dp.left=UnScaleByZoom(dp.left,zoom);
		dp.top=UnScaleByZoom(dp.top,zoom);
		dp.width=UnScaleByZoom(dp.width,zoom);
		dp.height=UnScaleByZoom(dp.height,zoom);
		dp.zoom=ZoomLevel::Min;
		/* A later native painter group always wins. Inside each model, use
		 * real camera-facing world depth rather than face emission order.
		 * Ground decals get their own group; mixed sprite ordering is unchanged. */
		const uint32_t first=_pending_mesh_faces.front().group;
		const uint32_t last=_pending_mesh_faces.back().group;
		const double range=double(last-first)+2.0;
		auto view_depth=[](const MeshVertex &v){return double(v.x)+v.y+2.0*v.z;};
		size_t group_end=0;
		double near_depth=0,far_depth=0;
		for (size_t fi=0;fi<count;++fi) {
			const auto &face=_pending_mesh_faces[fi];
			if(fi==group_end) {
				group_end=fi;
				near_depth=far_depth=view_depth(face.points[0]);
				while(group_end<count && _pending_mesh_faces[group_end].group==face.group) {
					const auto &g=_pending_mesh_faces[group_end++];
					for(size_t j=0;j<g.count;++j) {
						const double z=view_depth(g.points[j]);
						near_depth=std::max(near_depth,z);far_depth=std::min(far_depth,z);
					}
				}
			}
			using namespace IsometricPbr;
			auto edge=[&](size_t i)->Vec {
				return {double(face.points[i].x-face.points[0].x),double(face.points[i].y-face.points[0].y),double(face.points[i].z-face.points[0].z)};
			};
			const Vec n=Normalize(Cross(edge(1),edge(face.count-1)));
			const Vec t=MeshTangent(face.points,face.uv,face.count);
			const float mode=textures_disabled || face.surface==MaterialSurface::Solid ? 0.f : pbr_disabled ? 1.f : 2.f;
			auto push=[&](int i) {
				const float u=face.uv[i].x/float(CPU_MATERIAL_SIDE),v=face.uv[i].y/float(CPU_MATERIAL_SIDE);
				const auto &p=face.points[i];
				const Point xy=RemapCoords(p.x,p.y,p.z);
				const double local=face.model && near_depth>far_depth ?
					0.15+0.7*(view_depth(p)-far_depth)/(near_depth-far_depth):0.5;
				const float depth=float(1.0-(double(face.group-first)+local)/range);
				vertices.push_back({float(UnScaleByZoom(xy.x,zoom)-dp.left),float(UnScaleByZoom(xy.y,zoom)-dp.top),u,v,
					float(n.x),float(n.y),float(n.z),float(t.x),float(t.y),float(t.z),
					float(face.colour),float(static_cast<uint8_t>(face.surface)),mode,depth,
					float(p.x),float(p.y),float(p.z),face.model?1.f:0.f});
			};
			push(0);push(1);push(2);
			if (face.count==4) { push(0);push(2);push(3); }
		}
		const int phase=IsometricLightPhase();
		const double angle=(phase-12)*6.283185307179586/VISUAL_PHASES;
		const IsometricGpuLight light{float(IsometricSunX(angle)),float(ISOMETRIC_SUN_Y),float(std::max(0.12,std::sin(angle))),float(std::sin(angle))};
		rendered=DrawIsometricGpuBatch(vertices,dp,light,phase);
		if (!rendered) {
			_isometric_gpu_failed=true;
			Debug(Facility::Driver,Severity::Error,"Isometric GPU: batch failed, reverting to software meshes for this session");
		}
	}
	if (!rendered) {
		for (const auto &f:_pending_mesh_faces) {
			if (f.count==3) DrawMeshFaceCPU(std::array{f.points[0],f.points[1],f.points[2]},f.colour,f.surface,std::array{f.uv[0],f.uv[1],f.uv[2]});
			else DrawMeshFaceCPU(f.points,f.colour,f.surface,f.uv);
		}
	}
	const double elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
	if (rendered) { ++gpu_batches;gpu_faces+=count;gpu_ms+=elapsed; }
	else { ++cpu_batches;cpu_faces+=count;cpu_ms+=elapsed; }
	if (stats && (gpu_batches+cpu_batches)%120==0) {
		Debug(Facility::Driver,Severity::Error,"Isometric mesh totals: GPU batches={} faces={} ms={:.2f}; CPU batches={} faces={} ms={:.2f}",
			gpu_batches,gpu_faces,gpu_ms,cpu_batches,cpu_faces,cpu_ms);
	}
	_pending_mesh_faces.clear();
}

template <size_t N>
static void DrawMeshFace(const std::array<MeshVertex,N> &original,uint8_t colour,MaterialSurface surface=MaterialSurface::Solid)
{
	static_assert(N==3 || N==4);
	auto vertices=original;
	for (auto &v:vertices) v.z+=IsometricExtraHeight(v.z,_mesh_depth_anchor);
	if(_mesh_shadow_capture!=nullptr) {
		/* Coplanar painted accents do not need to be separate casters. The
		 * cap keeps prepass allocation bounded even on a dense city. */
		if(_mesh_shadow_capture->size()>299900)return;
		auto push=[&](size_t i){const auto &p=vertices[i];_mesh_shadow_capture->push_back({float(p.x),float(p.y),float(p.z)});};
		push(0);push(1);push(2);
		if constexpr(N==4){push(0);push(2);push(3);}
		return;
	}
	/* Collection extends beyond the clip to find shadow casters. Reject
	 * invisible faces before UV setup, rasterization or GPU upload. Shadow
	 * capture above intentionally bypasses this camera-space test. */
	Point minp=RemapCoords(vertices[0].x,vertices[0].y,vertices[0].z),maxp=minp;
	for(size_t i=1;i<N;++i) {
		const auto p=RemapCoords(vertices[i].x,vertices[i].y,vertices[i].z);
		minp.x=std::min(minp.x,p.x);minp.y=std::min(minp.y,p.y);
		maxp.x=std::max(maxp.x,p.x);maxp.y=std::max(maxp.y,p.y);
	}
	const int margin=ScaleByZoom(1,_cur_dpi->zoom);
	if(maxp.x<_cur_dpi->left-margin || maxp.y<_cur_dpi->top-margin ||
		minp.x>_cur_dpi->left+_cur_dpi->width+margin || minp.y>_cur_dpi->top+_cur_dpi->height+margin)return;
	std::array<Point,N> uv{};
	if (_mesh_ground_uv) {
		/* Natural terrain repeats over two tiles, reducing the obvious diamond
		 * pattern without introducing tile-edge UV discontinuities. */
		const bool natural=surface==MaterialSurface::Grass || surface==MaterialSurface::Earth ||
			surface==MaterialSurface::Snow || surface==MaterialSurface::Water;
		const int span=natural?2*TILE_SIZE:TILE_SIZE;
		const int off_x=natural?(_mesh_uv_origin.x%span+span)%span:0;
		const int off_y=natural?(_mesh_uv_origin.y%span+span)%span:0;
		for(size_t i=0;i<N;++i) uv[i]={(original[i].x-_mesh_uv_origin.x+off_x)*CPU_MATERIAL_SIDE/span,
			(original[i].y-_mesh_uv_origin.y+off_y)*CPU_MATERIAL_SIDE/span};
	} else {
		uv=ModelMaterialUV(original);
	}
	if (!IsometricGpuEnabled()) {
		FlushIsometricGpu();
		DrawMeshFaceCPU(vertices,colour,surface,uv);
		return;
	}
	if (_pending_mesh_faces.size()>=32768) FlushIsometricGpu();
	if (!IsometricGpuEnabled()) { DrawMeshFaceCPU(vertices,colour,surface,uv);return; }
	PendingMeshFace face{};
	std::copy(vertices.begin(),vertices.end(),face.points.begin());
	std::copy(uv.begin(),uv.end(),face.uv.begin());
	face.count=N;face.colour=colour;face.surface=surface;
	face.group=_mesh_in_model?_mesh_group:++_mesh_group;
	face.model=_mesh_in_model;
	_pending_mesh_faces.push_back(face);
}

/** Close-range geometry is bounded by native object/tile footprints. */
static bool IsometricDetailedModels()
{
	static const bool simple=std::getenv("OPENTTD_SIMPLE_MODELS")!=nullptr;
	return !simple && _settings_client.gui.isometric_detail && _cur_dpi->zoom<=ZoomLevel::Normal;
}

/** Chamfered eight-sided cross section, integer world coordinates.
 * Degenerate narrow facets collapse harmlessly; only camera-facing sides draw. */
static std::array<MeshVertex,8> MeshRing(int x0,int y0,int x1,int y1,int z)
{
	const int cx=std::max(1,(x1-x0)/4),cy=std::max(1,(y1-y0)/4);
	const int ax=std::min(x0+cx,(x0+x1)/2),bx=std::max(x1-cx,(x0+x1)/2);
	const int ay=std::min(y0+cy,(y0+y1)/2),by=std::max(y1-cy,(y0+y1)/2);
	return {{{ax,y0,z},{bx,y0,z},{x1,ay,z},{x1,by,z},{bx,y1,z},{ax,y1,z},{x0,by,z},{x0,ay,z}}};
}

static void DrawMeshRingSides(const std::array<MeshVertex,8> &lower,const std::array<MeshVertex,8> &upper,uint8_t colour,MaterialSurface surface)
{
	for(size_t i=0;i<8;++i) {
		const size_t j=(i+1)%8;
		const auto p=lower[i],q=lower[j];
		if(_mesh_shadow_capture==nullptr && (q.y-p.y)-(q.x-p.x)<=0)continue;
		const int shade=(q.y-p.y)>(p.x-q.x)?-1:0;
		DrawMeshFace(std::array{lower[i],lower[j],upper[j],upper[i]},static_cast<uint8_t>(colour+shade),surface);
	}
}

static void DrawMeshRingTop(const std::array<MeshVertex,8> &ring,MeshVertex centre,uint8_t colour,MaterialSurface surface)
{
	for(size_t i=0;i<8;++i)DrawMeshFace(std::array{ring[i],ring[(i+1)%8],centre},colour,surface);
}

static void DrawMeshBevel(int x0,int y0,int z0,int x1,int y1,int z1,uint8_t colour,MaterialSurface surface)
{
	if(x1<=x0||y1<=y0||z1<=z0)return;
	const auto low=MeshRing(x0,y0,x1,y1,z0);
	const int ix=x1-x0>=4?1:0,iy=y1-y0>=4?1:0;
	const auto high=MeshRing(x0+ix,y0+iy,x1-ix,y1-iy,z1);
	DrawMeshRingSides(low,high,colour,surface);
	DrawMeshRingTop(high,{(x0+x1)/2,(y0+y1)/2,z1},colour,surface);
}

/** Deterministic terrain decoration: no extra map entities or RNG changes. */
static void DrawIsometricTerrainDetail(int x,int y,int z,IsometricSurface type)
{
	static const bool disabled=std::getenv("OPENTTD_NO_TERRAIN_DETAILS")!=nullptr;
	if(disabled || !IsometricDetailedModels() || !IsValidTile(TileXY(x/TILE_SIZE,y/TILE_SIZE)) ||
		GetTileType(TileXY(x/TILE_SIZE,y/TILE_SIZE))!=TileType::Clear)return;
	AutoRestoreBackup detail_uv(_mesh_ground_uv,false);
	if(type!=IsometricSurface::Field)return;
	/* Raised crop rows terminate before the native fence line. */
	for(int u=3;u<=12;u+=3) {
		const MeshVertex a{x+u,y+2,z},b{x+u+1,y+2,z+1},c{x+u+1,y+14,z+1},d{x+u,y+14,z};
		DrawMeshFace(std::array{a,b,c,d},55,MaterialSurface::Field);
		DrawMeshFace(std::array{b,MeshVertex{x+u+2,y+2,z},MeshVertex{x+u+2,y+14,z},c},56,MaterialSurface::Field);
	}
}

/** Ground faces share map-corner heights; slope lighting is stable across zooms. */
static void DrawIsometricGround(const TileSpriteToDraw &ground)
{
	const int x = ground.x, y = ground.y, size = TILE_SIZE;
	AutoRestoreBackup ground_uv(_mesh_ground_uv,true);
	AutoRestoreBackup uv_origin(_mesh_uv_origin,Point{x,y});
	const int tx = x / size, ty = y / size;
	const MeshVertex a{x, y, static_cast<int>(TilePixelHeightOutsideMap(tx, ty))};
	const MeshVertex b{x + size, y, static_cast<int>(TilePixelHeightOutsideMap(tx + 1, ty))};
	const MeshVertex c{x + size, y + size, static_cast<int>(TilePixelHeightOutsideMap(tx + 1, ty + 1))};
	const MeshVertex d{x, y + size, static_cast<int>(TilePixelHeightOutsideMap(tx, ty + 1))};
	uint8_t base = ground.pal == 0 ? 35 : ground.pal == 1 ? 90 : 91;
	MaterialSurface surface = ground.pal == 0 ? MaterialSurface::Earth : MaterialSurface::Grass;
	const auto type = static_cast<IsometricSurface>(ground.pal);
	switch (type) {
		case IsometricSurface::Rough: base = 90; surface = MaterialSurface::Earth; break;
		case IsometricSurface::Rock: base = 8; surface = MaterialSurface::Stone; break;
		case IsometricSurface::Sand: base = 37; surface = MaterialSurface::Earth; break;
		case IsometricSurface::Snow: base = 13; surface = MaterialSurface::Snow; break;
		case IsometricSurface::Field: base = 56; surface = MaterialSurface::Field; break;
		case IsometricSurface::Sea: base = 156; surface = MaterialSurface::Water; break;
		case IsometricSurface::Canal: base = 157; surface = MaterialSurface::Water; break;
		case IsometricSurface::River: base = 99; surface = MaterialSurface::Water; break;
		case IsometricSurface::RoadNetwork: case IsometricSurface::RailNetwork: case IsometricSurface::StationTrack: case IsometricSurface::Crossing:
			if (ground.mesh_background == 1) { base = 35; surface = MaterialSurface::Earth; }
			if (ground.mesh_background == 2) { base = 9; surface = MaterialSurface::Concrete; }
			if (ground.mesh_background == 3) { base = 13; surface = MaterialSurface::Snow; }
			if (ground.mesh_background == 4) { base = 37; surface = MaterialSurface::Earth; }
			break;
		case IsometricSurface::UrbanRoadX: case IsometricSurface::UrbanRoadY: base = 10; surface = MaterialSurface::Stone; break;
		case IsometricSurface::BareRoadX: case IsometricSurface::BareRoadY:
		case IsometricSurface::BareRailX: case IsometricSurface::BareRailY: base = 35; surface = MaterialSurface::Earth; break;
		default: break;
	}
	const bool network=type==IsometricSurface::RoadNetwork || type==IsometricSurface::RailNetwork || type==IsometricSurface::StationTrack || type==IsometricSurface::Crossing;
	const bool flat=a.z==b.z && b.z==c.z && c.z==d.z;
	/* Only native planar, foundation-free networks enter this path. */
	if(flat || (network && a.z+c.z==b.z+d.z)) {
		auto surface_z=[&](int u,int v) {return a.z+((b.z-a.z)*u+(d.z-a.z)*v)/size;};
		DrawMeshFace(std::array{a, b, c, d}, base, surface);
		if (network) {
			auto vertex = [&](int u,int w) -> MeshVertex { return {x+u,y+w,surface_z(u,w)}; };
			auto rect = [&](int u0,int v0,int u1,int v1,uint8_t colour,MaterialSurface mat) {
				DrawMeshFace(std::array{vertex(u0,v0),vertex(u1,v0),vertex(u1,v1),vertex(u0,v1)},colour,mat);
			};
			if(type==IsometricSurface::Crossing) {
				/* Road axis is perpendicular to the native track bit. */
				if(ground.mesh_bits&1)rect(3,0,13,16,5,MaterialSurface::Asphalt);
				else rect(0,3,16,13,5,MaterialSurface::Asphalt);
			}
			if (type == IsometricSurface::RoadNetwork) {
				/* Native RoadBit order: NW, SW, SE, NE. */
				if(ground.mesh_background==2) {
					/* Separate curb material framing urban pavement. */
					rect(2,2,14,14,10,MaterialSurface::Concrete);
					if(ground.mesh_bits&1)rect(2,0,14,3,10,MaterialSurface::Concrete);
					if(ground.mesh_bits&2)rect(13,2,16,14,10,MaterialSurface::Concrete);
					if(ground.mesh_bits&4)rect(2,13,14,16,10,MaterialSurface::Concrete);
					if(ground.mesh_bits&8)rect(0,2,3,14,10,MaterialSurface::Concrete);
				}
				rect(3,3,13,13,5,MaterialSurface::Asphalt);
				if (ground.mesh_bits & 1) rect(3,0,13,3,5,MaterialSurface::Asphalt);
				if (ground.mesh_bits & 2) rect(13,3,16,13,5,MaterialSurface::Asphalt);
				if (ground.mesh_bits & 4) rect(3,13,13,16,5,MaterialSurface::Asphalt);
				if (ground.mesh_bits & 8) rect(0,3,3,13,5,MaterialSurface::Asphalt);
				if (ground.mesh_bits == 10 || ground.mesh_bits == 5) {
					if (ground.mesh_bits == 10) { rect(1,7,5,8,13,MaterialSurface::Solid); rect(9,7,13,8,13,MaterialSurface::Solid); }
					else { rect(7,1,8,5,13,MaterialSurface::Solid); rect(7,9,8,13,13,MaterialSurface::Solid); }
				}
			} else {
				/* Native Track order: X,Y,Upper,Lower,Left,Right. The 4 corner
				 * tracks follow quadratic curves between the correct tile edges. */
				static constexpr std::array<std::array<Point,3>,6> curves{{
					{{{0,8},{8,8},{16,8}}}, {{{8,0},{8,8},{8,16}}},
					{{{0,8},{0,0},{8,0}}}, {{{16,8},{16,16},{8,16}}},
					{{{8,0},{16,0},{16,8}}}, {{{0,8},{0,16},{8,16}}}
				}};
				/* Build each ribbon with a shared analytic tangent at every
				 * sample; join points agree between segments and tile edges.
				 * Draw ballast across all tracks first, then sleepers and rails,
				 * so crossing routes no longer erase one another's steel. */
				const bool detail=IsometricDetailedModels();
				struct RailSample { double x,y,nx,ny; };
				auto sample=[](const std::array<Point,3> &p,double t)->RailSample {
					const double s=1-t;
					const double dx=2*(s*(p[1].x-p[0].x)+t*(p[2].x-p[1].x));
					const double dy=2*(s*(p[1].y-p[0].y)+t*(p[2].y-p[1].y));
					const double len=std::max(.001,std::sqrt(dx*dx+dy*dy));
					return {s*s*p[0].x+2*s*t*p[1].x+t*t*p[2].x,
						s*s*p[0].y+2*s*t*p[1].y+t*t*p[2].y,-dy/len,dx/len};
				};
				auto at=[&](RailSample p,double offset,int elevation)->MeshVertex {
					const int u=std::clamp(static_cast<int>(std::lround(p.x+p.nx*offset)),0,16);
					const int v=std::clamp(static_cast<int>(std::lround(p.y+p.ny*offset)),0,16);
					return {x+u,y+v,surface_z(u,v)+elevation};
				};
				auto ribbon=[&](RailSample p,RailSample q,double lo,double hi,int elevation,uint8_t col,MaterialSurface mat,bool sides) {
					const auto p0=at(p,lo,elevation),p1=at(p,hi,elevation),q0=at(q,lo,elevation),q1=at(q,hi,elevation);
					if(sides && elevation>0) {
						auto low=[](MeshVertex v){--v.z;return v;};
						if((q0.y-p0.y)-(q0.x-p0.x)>0)DrawMeshFace(std::array{low(p0),low(q0),q0,p0},col-2,mat);
						else DrawMeshFace(std::array{low(q1),low(p1),p1,q1},col-2,mat);
					}
					DrawMeshFace(std::array{p0,q0,q1,p1},col,mat);
				};
				for(int stage=0;stage<3;++stage) {
					for(size_t track=0;track<curves.size();++track) {
						if(!(ground.mesh_bits&(1u<<track)))continue;
						const auto &curve=curves[track];
						const int segments=detail && track>=2?8:4;
						for(int k=0;k<segments;++k) {
							const double t0=double(k)/segments,t1=double(k+1)/segments;
							const auto p=sample(curve,t0),q=sample(curve,t1);
							if(stage==0) {
								if(type!=IsometricSurface::Crossing)ribbon(p,q,-4,4,0,8,ground.mesh_rail_style?MaterialSurface::Concrete:MaterialSurface::Stone,false);
							}else if(stage==1 && ground.mesh_rail_style==0 && type!=IsometricSurface::Crossing && (segments==4 || k%2==0)) {
								const auto s=sample(curve,t0+(t1-t0)*.20),e=sample(curve,t0+(t1-t0)*.85);
								ribbon(s,e,-3,3,0,34,MaterialSurface::Wood,false);
							}else if(stage==2) {
								/* One world-unit rail height only at close zoom. The
								 * track surface/collision model remains native. */
								const int height=detail && type!=IsometricSurface::Crossing?1:0;
								const bool reserved=(ground.mesh_reserved & (1u<<track))!=0;
								const uint8_t colour=reserved?164:12;
								const auto material=reserved?MaterialSurface::PaintedMetal:MaterialSurface::Metal;
								if(ground.mesh_rail_style==1) {
									ribbon(p,q,-1,1,height,reserved?164:10,reserved?MaterialSurface::PaintedMetal:MaterialSurface::Concrete,detail);
								}else if(ground.mesh_rail_style==2) {
									ribbon(p,q,-3,-1,height,colour,material,detail);
									ribbon(p,q,1,3,height,colour,material,detail);
								}else {
									ribbon(p,q,-3,-2,height,colour,material,detail);
									ribbon(p,q,2,3,height,colour,material,detail);
								}
							}
						}
					}
				}
			}
			return;
		}
		const bool road = IsRoadSurface(type);
		const bool rail = IsRailSurface(type);
		if (!road && !rail) {
			DrawIsometricTerrainDetail(x,y,a.z,type);
			return;
		}
		const bool along_x = type == IsometricSurface::RoadX || type == IsometricSurface::RailX ||
			type == IsometricSurface::UrbanRoadX || type == IsometricSurface::BareRoadX || type == IsometricSurface::BareRailX;
		/* Flat surface decals share the tile plane: no visible seams at edges. */
		auto strip = [&](int u0, int v0, int u1, int v1, uint8_t col, MaterialSurface mat = MaterialSurface::Solid) {
			auto vertex = [&](int u, int v) -> MeshVertex { return {x + (along_x ? u : v), y + (along_x ? v : u), a.z}; };
			DrawMeshFace(std::array{vertex(u0,v0),vertex(u1,v0),vertex(u1,v1),vertex(u0,v1)}, col, mat);
		};
		if (road) {
			strip(0, 2, size, 14, 8, MaterialSurface::Stone);
			strip(0, 3, size, 13, 5, MaterialSurface::Asphalt);
			for (int i = 1; i < size; i += 8) strip(i, 7, std::min(i + 4, size), 8, 13);
		} else {
			strip(0, 3, size, 13, 8, MaterialSurface::Stone);
			for (int i = 0; i < size; i += 4) strip(i, 4, std::min(i + 2, size), 12, 34, MaterialSurface::Wood);
			strip(0, 5, size, 6, 12);
			strip(0, 10, size, 11, 12);
		}
		return;
	}

	/* Match the native terrain height at the tile centre. */
	const int centre = GetSlopePixelZ(x + size / 2, y + size / 2, false);
	auto face = [base, surface](MeshVertex p, MeshVertex q, MeshVertex r) {
		const int nx = (q.y - p.y) * (r.z - p.z) - (q.z - p.z) * (r.y - p.y);
		const int ny = (q.z - p.z) * (r.x - p.x) - (q.x - p.x) * (r.z - p.z);
		static const bool no_pbr=std::getenv("OPENTTD_NO_PBR")!=nullptr;
		const bool flat_shading=no_pbr || _cur_dpi->zoom>ZoomLevel::Normal || BlitterFactory::GetCurrentBlitter()->GetScreenDepth()!=32;
		const int shade = flat_shading ? (nx + ny > 0 ? 1 : nx + ny < 0 ? -1 : 0) : 0;
		DrawMeshFace(std::array{p, q, r}, static_cast<uint8_t>(base + shade), surface);
	};
	/* At close zoom split non-planar terrain into eight facets around the
	 * authoritative centre. Shared edge midpoints are interpolated from the
	 * same corner heights on both tiles, without changing native heights. */
	const bool complex=std::min(std::abs(a.z+c.z-centre*2),std::abs(b.z+d.z-centre*2))>1;
	if(complex && IsometricDetailedModels()) {
		auto halfway=[](MeshVertex p,MeshVertex q)->MeshVertex {
			return {(p.x+q.x)/2,(p.y+q.y)/2,(p.z+q.z)/2};
		};
		const std::array<MeshVertex,8> perimeter{a,halfway(a,b),b,halfway(b,c),c,halfway(c,d),d,halfway(d,a)};
		const MeshVertex mid{x+size/2,y+size/2,centre};
		for(size_t i=0;i<perimeter.size();++i)face(perimeter[i],perimeter[(i+1)%perimeter.size()],mid);
	} else if (complex) {
		const MeshVertex mid{x+size/2,y+size/2,centre};
		face(a,b,mid);face(b,c,mid);face(c,d,mid);face(d,a,mid);
	} else if (std::abs(a.z + c.z - centre * 2) <= std::abs(b.z + d.z - centre * 2)) {
		face(a, b, c);
		face(a, c, d);
	} else {
		face(a, b, d);
		face(b, c, d);
	}
}

/** Draw a closed rectangular volume's three visible faces. */
static void DrawMeshBox(int x0, int y0, int z0, int x1, int y1, int z1, uint8_t left, uint8_t right, uint8_t top,
		MaterialSurface walls = MaterialSurface::Solid, MaterialSurface roof = MaterialSurface::Solid)
{
	const MeshVertex a{x0, y0, z1}, b{x1, y0, z1}, c{x1, y1, z1}, d{x0, y1, z1};
	const MeshVertex e{x1, y0, z0}, f{x1, y1, z0}, g{x0, y1, z0};
	DrawMeshFace(std::array{b, e, f, c}, left, walls);
	DrawMeshFace(std::array{c, f, g, d}, right, walls);
	DrawMeshFace(std::array{a, b, c, d}, top, roof);
	if(_mesh_shadow_capture!=nullptr) {
		const MeshVertex h{x0,y0,z0};
		DrawMeshFace(std::array{a,h,e,b},left,walls);
		DrawMeshFace(std::array{d,g,h,a},right,walls);
	}
}

static void DrawIsometricModel(const ParentSpriteToDraw &ps, const IsometricModel &model)
{
	++_mesh_group;
	AutoRestoreBackup depth_anchor(_mesh_depth_anchor,model.depth_anchor);
	AutoRestoreBackup in_model(_mesh_in_model,true);
	const int x0 = ps.xmin, x1 = ps.xmax + 1;
	const int y0 = ps.ymin, y1 = ps.ymax + 1;
	const int z0 = ps.zmin, z1 = ps.zmax + 1;
	const int x = (x0 + x1) / 2, y = (y0 + y1) / 2;
	const bool detail=IsometricDetailedModels();
	if(model.kind==IsometricAssetKind::StationCanopy) {
		const bool along_x=model.direction==0;
		const int eaves=z0+std::max(1,(z1-z0)/3);
		auto v=[&](int u,int w,int h)->MeshVertex{return along_x?MeshVertex{u,w,h}:MeshVertex{w,u,h};};
		const int lo=along_x?x0:y0,hi=along_x?x1:y1,side0=along_x?y0:x0,side1=along_x?y1:x1,mid=(side0+side1)/2;
		DrawMeshFace(std::array{v(lo,side0,eaves),v(hi,side0,eaves),v(hi,mid,z1),v(lo,mid,z1)},10,MaterialSurface::Metal);
		DrawMeshFace(std::array{v(lo,mid,z1),v(hi,mid,z1),v(hi,side1,eaves),v(lo,side1,eaves)},11,MaterialSurface::Metal);
		DrawMeshFace(std::array{v(hi,side0,eaves),v(hi,side1,eaves),v(hi,mid,z1)},8,MaterialSurface::Metal);
		return;
	}
	if(model.kind==IsometricAssetKind::StationColumn || model.kind==IsometricAssetKind::StopStructure) {
		const auto mat=model.kind==IsometricAssetKind::StationColumn?MaterialSurface::Metal:MaterialSurface::Brick;
		DrawMeshBox(x0,y0,z0,x1,y1,z1,7,8,10,mat,MaterialSurface::Metal);
		return;
	}
	if(model.kind==IsometricAssetKind::StationBuilding) {
		const int eaves=std::max(z0+1,z1-2);
		DrawMeshBox(x0,y0,z0,x1,y1,eaves,73,75,8,MaterialSurface::Brick);
		DrawMeshBox(x0,y0,eaves,x1,y1,z1,6,7,10,MaterialSurface::Metal);
		for(int u=x0+1;u+1<x1;u+=3)DrawMeshFace(std::array{MeshVertex{u,y1,z0+2},MeshVertex{u+1,y1,z0+2},MeshVertex{u+1,y1,eaves-1},MeshVertex{u,y1,eaves-1}},IsometricNightLightsEnabled()?47:19,MaterialSurface::Glass);
		for(int v=y0+1;v+1<y1;v+=3)DrawMeshFace(std::array{MeshVertex{x1,v,z0+2},MeshVertex{x1,v+1,z0+2},MeshVertex{x1,v+1,eaves-1},MeshVertex{x1,v,eaves-1}},IsometricNightLightsEnabled()?47:19,MaterialSurface::Glass);
		return;
	}
	if(model.kind==IsometricAssetKind::CrossingGate) {
		if(model.direction==1) {
			const bool along_x=x1-x0>=y1-y0;
			const int len=along_x?x1-x0:y1-y0;
			for(int u=0;u<len;u+=2) {
				const int end=std::min(len,u+2);
				const uint8_t col=(u/2)%2?13:164;
				if(along_x)DrawMeshBox(x0+u,y0,z0,x0+end,y1,z1,col,col,col);
				else DrawMeshBox(x0,y0+u,z0,x1,y0+end,z1,col,col,col);
			}
			return;
		}
		/* Independent roadside warning posts. */
		const int head=std::max(z0+1,z1-2);
		DrawMeshBox(x0,y0,z0,x1,y1,head,8,9,10,MaterialSurface::Metal);
		DrawMeshBox(x0,y0,head,x1,y1,z1,3,4,model.material,MaterialSurface::PaintedMetal);
		DrawMeshFace(std::array{MeshVertex{x1,y0,head},MeshVertex{x1,y1,head},MeshVertex{x1,y1,z1},MeshVertex{x1,y0,z1}},model.material,MaterialSurface::Solid);
		return;
	}
	if(model.kind==IsometricAssetKind::TunnelCap) {
		DrawMeshBox(x0,y0,z0,x1,y1,z1,7,8,10,MaterialSurface::Stone,MaterialSurface::Grass);
		return;
	}
	if(model.kind==IsometricAssetKind::DockPier) {
		const int deck=std::min(z1-1,z0+2);
		DrawMeshBox(x0,y0,deck,x1,y1,std::min(z1,deck+2),34,35,36,MaterialSurface::Wood);
		for(int u=x0;u<x1;u+=std::max(1,x1-x0-1))for(int v=y0;v<y1;v+=std::max(1,y1-y0-1))
			DrawMeshBox(u,v,z0,std::min(u+1,x1),std::min(v+1,y1),deck,7,8,10,MaterialSurface::Concrete);
		return;
	}
	if(model.kind==IsometricAssetKind::RailSignal) {
		const int head=std::max(z0+1,z1-2);
		DrawMeshBox(x0,y0,z0,x1,y1,head,6,7,8,MaterialSurface::Metal);
		DrawMeshBox(x0,y0,head,x1,y1,z1,3,4,model.material,MaterialSurface::PaintedMetal);
		const int top=std::min(z1,head+1);
		if(model.direction==0 || model.direction==5 || model.direction==6)
			DrawMeshFace(std::array{MeshVertex{x1,y0,head},MeshVertex{x1,y1,head},MeshVertex{x1,y1,top},MeshVertex{x1,y0,top}},model.material,MaterialSurface::Solid);
		if(model.direction==2 || model.direction==4 || model.direction==6)
			DrawMeshFace(std::array{MeshVertex{x0,y1,head},MeshVertex{x1,y1,head},MeshVertex{x1,y1,top},MeshVertex{x0,y1,top}},model.material,MaterialSurface::Solid);
		DrawMeshFace(std::array{MeshVertex{x0,y0,z1},MeshVertex{x1,y0,z1},MeshVertex{x1,y1,z1},MeshVertex{x0,y1,z1}},model.material,MaterialSurface::Solid);
		return;
	}
	if(model.kind==IsometricAssetKind::StreetLamp) {
		const int head=std::max(z0+1,z1-2);
		DrawMeshBox(x0,y0,z0,x0+1,y0+1,head,6,7,9,MaterialSurface::Metal);
		DrawMeshBox(x0,y0,head,x1,y1,z1,5,7,10,MaterialSurface::Metal);
		if(IsometricNightLightsEnabled()) {
			DrawMeshFace(std::array{MeshVertex{x1,y0,head},MeshVertex{x1,y1,head},MeshVertex{x1,y1,z1-1},MeshVertex{x1,y0,z1-1}},47,MaterialSurface::Solid);
			DrawMeshFace(std::array{MeshVertex{x0,y1,head},MeshVertex{x1,y1,head},MeshVertex{x1,y1,z1-1},MeshVertex{x0,y1,z1-1}},47,MaterialSurface::Solid);
		}
		return;
	}
	if(model.kind==IsometricAssetKind::TerrainRock || model.kind==IsometricAssetKind::TerrainGrass) {
		const bool rock=model.kind==IsometricAssetKind::TerrainRock;
		DrawMeshBevel(x0,y0,z0,x1,y1,z1,rock?8:88,rock?MaterialSurface::Stone:MaterialSurface::Grass);
		return;
	}
	if (model.kind == IsometricAssetKind::Tree) {
		const int canopy = z0 + (z1 - z0) / 3;
		if(detail && z1-z0>=8 && x1-x0>=4 && y1-y0>=4) {
			const int height=z1-z0;
			const bool conifer=model.material%3==0;
			DrawMeshBevel(x-1,y-1,z0,x+1,y+1,canopy+2,34,MaterialSurface::Wood);
			if(conifer) {
				for(int tier=0;tier<3;++tier) {
					const int inset=tier/2;
						const int bottom=canopy+tier*(z1-canopy)/4;
					const int top=std::min(z1,bottom+height/2);
					const auto ring=MeshRing(x0+inset,y0+inset,x1-inset,y1-inset,bottom);
					for(size_t i=0;i<8;++i) {
						const auto p=ring[i],q=ring[(i+1)%8];
						if(_mesh_shadow_capture!=nullptr || (q.y-p.y)-(q.x-p.x)>0)DrawMeshFace(std::array{p,q,MeshVertex{x,y,top}},static_cast<uint8_t>(88+tier),MaterialSurface::Grass);
					}
				}
			} else {
				const auto low=MeshRing(x0+1,y0+1,x1-1,y1-1,canopy);
				const auto middle=MeshRing(x0,y0,x1,y1,z0+height*2/3);
				const auto upper=MeshRing(x0+1,y0+1,x1-1,y1-1,z1-2);
				DrawMeshRingSides(low,middle,88,MaterialSurface::Grass);
				DrawMeshRingSides(middle,upper,90,MaterialSurface::Grass);
				DrawMeshRingTop(upper,{x,y,z1},91,MaterialSurface::Grass);
			}
			return;
		}
		DrawMeshBox(x - 1, y - 1, z0, x + 1, y + 1, canopy + 1, 33, 34, 35, MaterialSurface::Wood);
		const MeshVertex b{x1, y0, canopy}, c{x1, y1, canopy}, d{x0, y1, canopy}, tip{x, y, z1};
		DrawMeshFace(std::array{b, c, tip}, 85, MaterialSurface::Grass);
		DrawMeshFace(std::array{c, d, tip}, 91, MaterialSurface::Grass);
		if(_mesh_shadow_capture!=nullptr) {
			const MeshVertex a{x0,y0,canopy};
			DrawMeshFace(std::array{a,b,tip},85,MaterialSurface::Grass);
			DrawMeshFace(std::array{d,a,tip},91,MaterialSurface::Grass);
		}
		return;
	}

	/* Asset details remain within the original sprite sorting bounds. */
	auto windows = [&](int bottom, int top, uint8_t glass, int spacing) {
		if (_cur_dpi->zoom > ZoomLevel::Normal || top <= bottom) return;
		const int width=detail?2:1;
		const bool night=IsometricNightLightsEnabled() && (model.kind==IsometricAssetKind::House || model.kind==IsometricAssetKind::Industry);
		auto lit=[&](int u) {
			const uint32_t seed=static_cast<uint32_t>(x0)*73856093u ^ static_cast<uint32_t>(y0)*19349663u ^ static_cast<uint32_t>(u+bottom)*83492791u;
			return night && ((seed^(seed>>13))%5u)<3u;
		};
		for (int u = y0 + 1; u + width < y1; u += spacing) {
			DrawMeshFace(std::array{MeshVertex{x1,u,bottom}, MeshVertex{x1,u+width,bottom}, MeshVertex{x1,u+width,top}, MeshVertex{x1,u,top}}, lit(u)?47:glass, lit(u)?MaterialSurface::Solid:MaterialSurface::Glass);
		}
		for (int u = x0 + 1; u + width < x1; u += spacing) {
			DrawMeshFace(std::array{MeshVertex{u,y1,bottom}, MeshVertex{u+width,y1,bottom}, MeshVertex{u+width,y1,top}, MeshVertex{u,y1,top}}, lit(u+11)?47:glass, lit(u+11)?MaterialSurface::Solid:MaterialSurface::Glass);
		}
	};
	if (model.kind == IsometricAssetKind::DepotWall || model.kind == IsometricAssetKind::DepotRoof) {
		const bool roof = model.kind == IsometricAssetKind::DepotRoof;
		DrawMeshBox(x0,y0,z0,x1,y1,z1,roof?5:73,roof?6:74,roof?8:75,
			roof?MaterialSurface::Metal:MaterialSurface::Brick,roof?MaterialSurface::Metal:MaterialSurface::Concrete);
		return;
	}
	if (model.kind == IsometricAssetKind::Platform || model.kind == IsometricAssetKind::BridgeRailing || model.kind == IsometricAssetKind::Buoy) {
		if(detail && model.kind==IsometricAssetKind::BridgeRailing && z1-z0>=2) {
			const bool along_x=x1-x0>=y1-y0;
			const int len=along_x?x1-x0:y1-y0;
			for(int u=0;u<len;u+=4) {
				const int end=std::min(len,u+1);
				if(along_x)DrawMeshBox(x0+u,y0,z0,x0+end,y1,z1,6,7,9,MaterialSurface::Metal);
				else DrawMeshBox(x0,y0+u,z0,x1,y0+end,z1,6,7,9,MaterialSurface::Metal);
			}
			DrawMeshBox(x0,y0,z1-1,x1,y1,z1,6,7,10,MaterialSurface::Metal);
			return;
		}
		const bool buoy = model.kind == IsometricAssetKind::Buoy;
		const uint8_t colour = buoy ? 164 : model.kind == IsometricAssetKind::Platform ? 10 : 7;
		DrawMeshBox(x0,y0,z0,x1,y1,z1,colour-1,colour,colour+1,buoy ? MaterialSurface::PaintedMetal : MaterialSurface::Concrete,MaterialSurface::Concrete);
		if(detail && model.kind==IsometricAssetKind::Platform) {
			if(x1-x0>=y1-y0) {
				for(int v:{y0,y1-1})DrawMeshFace(std::array{MeshVertex{x0,v,z1},MeshVertex{x1,v,z1},MeshVertex{x1,v+1,z1},MeshVertex{x0,v+1,z1}},47,MaterialSurface::Solid);
			}else{
				for(int u:{x0,x1-1})DrawMeshFace(std::array{MeshVertex{u,y0,z1},MeshVertex{u+1,y0,z1},MeshVertex{u+1,y1,z1},MeshVertex{u,y1,z1}},47,MaterialSurface::Solid);
			}
		}
		return;
	}
	if (model.kind == IsometricAssetKind::BridgeDeck || model.kind == IsometricAssetKind::BridgeRailDeck) {
		DrawMeshBox(x0,y0,z0,x1,y1,z1,6,7,8,MaterialSurface::Concrete,MaterialSurface::Asphalt);
		if (model.kind == IsometricAssetKind::BridgeRailDeck) {
			const bool along_x = x1-x0 >= y1-y0;
			auto strip = [&](int pos) {
				if (along_x) DrawMeshFace(std::array{MeshVertex{x0,pos,z1},MeshVertex{x1,pos,z1},MeshVertex{x1,pos+1,z1},MeshVertex{x0,pos+1,z1}},12,MaterialSurface::Metal);
				else DrawMeshFace(std::array{MeshVertex{pos,y0,z1},MeshVertex{pos+1,y0,z1},MeshVertex{pos+1,y1,z1},MeshVertex{pos,y1,z1}},12,MaterialSurface::Metal);
			};
			strip((along_x?y:x) - 2);
			/* Correct centre in the perpendicular dimension. */
			strip((along_x?y:x) + 2);
		}
		return;
	}
	if (model.kind == IsometricAssetKind::Train || model.kind == IsometricAssetKind::RoadVehicle ||
			model.kind == IsometricAssetKind::Ship || model.kind == IsometricAssetKind::Aircraft || model.kind==IsometricAssetKind::Helicopter ||
			model.kind == IsometricAssetKind::SteamLocomotive || model.kind == IsometricAssetKind::PassengerCoach ||
			model.kind == IsometricAssetKind::FreightWagon || model.kind == IsometricAssetKind::Bus) {
		if (model.direction < 8) {
			/* Direction is native screen compass; fit the oriented volume within
			 * the native world-space sorting box, including diagonal turns. */
			static constexpr std::array<Point,8> dirs{{{-1,-1},{-1,0},{-1,1},{0,1},{1,1},{1,0},{1,-1},{0,-1}}};
			const Point d = dirs[model.direction];
			const double inv = d.x != 0 && d.y != 0 ? 0.70710678118 : 1.0;
			const double fx=d.x*inv,fy=d.y*inv;
			const double cx=(x0+x1)*0.5,cy=(y0+y1)*0.5;
			const double length = (model.direction&1) ? std::max(x1-x0,y1-y0)*0.48 : std::min(x1-x0,y1-y0)*0.60;
			const double width = (model.direction&1) ? std::min(x1-x0,y1-y0)*0.44 : length*0.40;
			auto vertex = [&](double u,double w,int z) -> MeshVertex {
				return {std::clamp(static_cast<int>(std::lround(cx+u*fx-w*fy)),x0,x1),
					std::clamp(static_cast<int>(std::lround(cy+u*fy+w*fx)),y0,y1),z};
			};
			auto prism = [&](double lo,double hi,double half,int bottom,int top,uint8_t col,MaterialSurface mat) {
				if (top<=bottom) return;
				const std::array<MeshVertex,4> roof{vertex(lo,-half,top),vertex(hi,-half,top),vertex(hi,half,top),vertex(lo,half,top)};
				for (size_t i=0;i<4;++i) {
					auto p=roof[i],q=roof[(i+1)&3];
					/* CCW footprint; outward normal = (dy,-dx). */
					if ((q.y-p.y)-(q.x-p.x)<=0) continue;
					auto pb=p,qb=q; pb.z=bottom; qb.z=bottom;
					DrawMeshFace(std::array{p,q,qb,pb},col,mat);
				}
				DrawMeshFace(roof,col,mat);
			};
			const int deck=std::min(z0+1,z1);
			auto end_panel=[&](double u,double half,int bottom,int top,uint8_t col) {
				if(top<=bottom || u*(fx+fy)<0)return;
				DrawMeshFace(std::array{vertex(u,-half,bottom),vertex(u,half,bottom),vertex(u,half,top),vertex(u,-half,top)},col,MaterialSurface::Solid);
			};
			auto side_windows=[&](double lo,double hi,double half,int bottom,int top,int count) {
				if(top<=bottom || count<=0)return;
				for(double sign:{-1.,1.}) {
					if(sign*(fx-fy)<0)continue;
					for(int i=0;i<count;++i) {
						const double a=lo+(hi-lo)*i/count,b=lo+(hi-lo)*(i+.68)/count;
						DrawMeshFace(std::array{vertex(a,sign*half,bottom),vertex(b,sign*half,bottom),vertex(b,sign*half,top),vertex(a,sign*half,top)},
							IsometricNightLightsEnabled()?47:19,IsometricNightLightsEnabled()?MaterialSurface::Solid:MaterialSurface::Glass);
					}
				}
			};
			const bool coach=model.kind==IsometricAssetKind::PassengerCoach || model.kind==IsometricAssetKind::Bus;
			if(detail && z1-deck>=2 && length>=2 && (coach || model.kind==IsometricAssetKind::SteamLocomotive || model.kind==IsometricAssetKind::FreightWagon)) {
				prism(-length,length,width,z0,deck,4,MaterialSurface::Metal);
				if(coach) {
					prism(-length*.96,length*.96,width*.85,deck,z1-1,model.material,MaterialSurface::PaintedMetal);
					prism(-length*.94,length*.94,width*.8,z1-1,z1,9,MaterialSurface::PaintedMetal);
					side_windows(-length*.82,length*.82,width*.85,deck,z1-1,model.kind==IsometricAssetKind::Bus?3:4);
					end_panel(length*.96,width*.65,deck,z1-1,19);
				}else if(model.kind==IsometricAssetKind::SteamLocomotive){
					const int boiler=std::max(deck+1,z1-1);
					prism(-length*.92,length*.85,width*.62,deck,boiler,5,MaterialSurface::PaintedMetal);
					prism(-length*.92,-length*.36,width*.85,deck,z1,model.material,MaterialSurface::PaintedMetal);
					prism(length*.48,length*.72,width*.24,boiler,z1,3,MaterialSurface::Metal);
					prism(-length*.08,length*.12,width*.3,boiler,z1,7,MaterialSurface::Metal);
				}else{
					const int rim=std::max(deck+1,z1-1);
					prism(-length*.95,length*.95,width*.88,deck,rim,model.material,MaterialSurface::PaintedMetal);
					prism(-length*.88,length*.88,width*.76,rim,z1,8,MaterialSurface::Stone);
					prism(-length*.98,-length*.76,width*.9,rim,z1,model.material,MaterialSurface::Metal);
					prism(length*.76,length*.98,width*.9,rim,z1,model.material,MaterialSurface::Metal);
				}
				if(model.kind==IsometricAssetKind::Bus || model.kind==IsometricAssetKind::SteamLocomotive)
					end_panel(length*.96,width*.45,z0,deck,IsometricNightLightsEnabled()?47:12);
				return;
			}
			if(model.kind==IsometricAssetKind::Helicopter) {
				prism(-length*.35,length*.95,width*.66,z0,z1-1,model.material,MaterialSurface::PaintedMetal);
				prism(-length,-length*.25,width*.18,deck,z1-1,model.material,MaterialSurface::PaintedMetal);
				prism(length*.40,length*.90,width*.60,z1-1,z1,19,MaterialSurface::Glass);
				prism(-length*.20,length*.20,width*.24,z1-1,z1,8,MaterialSurface::Metal);
				/* Native animated rotor vehicle is drawn separately. */
			} else if (model.kind == IsometricAssetKind::Aircraft) {
				prism(-length*0.25,length*0.25,length*0.90,z0,deck,12,MaterialSurface::PaintedMetal);
				if(detail)prism(-length*.95,-length*.62,length*.48,z0,deck,11,MaterialSurface::PaintedMetal);
				prism(-length,length,width*0.45,z0,z1,model.material,MaterialSurface::PaintedMetal);
				prism(length*0.5,length,width*0.4,std::max(z0,z1-1),z1,19,MaterialSurface::Glass);
			} else if (model.kind == IsometricAssetKind::Ship) {
				const int hull_top = std::min(z0+2,z1);
				prism(-length,length,width,z0,hull_top,model.material,MaterialSurface::PaintedMetal);
				prism(-length*0.65,length*0.1,width*0.7,hull_top,z1,12,MaterialSurface::PaintedMetal);
				if(detail && z1>hull_top)prism(length*.12,length*.63,width*.68,hull_top,std::min(z1,hull_top+1),34,MaterialSurface::Wood);
				prism(-length*0.1,length*0.15,width*0.66,std::max(hull_top,z1-1),z1,19,MaterialSurface::Glass);
			} else {
				prism(-length,length,width,z0,deck,4,MaterialSurface::Metal);
				if(detail && z1-deck>=2 && length>=2) {
					const int belt=std::min(deck+1,z1);
					const bool road=model.kind==IsometricAssetKind::RoadVehicle || model.kind==IsometricAssetKind::Bus;
					prism(-length*.93,length*.93,width*.90,deck,belt,model.material,MaterialSurface::PaintedMetal);
					prism(-length*.90,length*(road?.20:.90),width*.83,belt,z1,model.material,MaterialSurface::PaintedMetal);
					if(road) {
						prism(length*.22,length*.93,width*.82,belt,z1,model.material,MaterialSurface::PaintedMetal);
						prism(length*.63,length*.91,width*.84,z1-1,z1,19,MaterialSurface::Glass);
						end_panel(length*.93,width*.6,deck,belt,IsometricNightLightsEnabled()?47:12);
					} else {
						prism(length*.54,length*.92,width*.86,z1-1,z1,19,MaterialSurface::Glass);
						/* Side glazing and roof ventilation detail for the train body. */
						prism(-length*.45,length*.35,width*.86,z1-1,z1,18,MaterialSurface::Glass);
					}
				} else {
					prism(-length*0.92,length*0.92,width*0.88,deck,z1,model.material,MaterialSurface::PaintedMetal);
					prism(length*0.35,length*0.9,width*0.86,std::max(deck,z1-1),z1,19,MaterialSurface::Glass);
				}
			}
			return;
		}
		const int deck = std::min(z0 + 2, z1);
		const uint8_t body = model.material;
		DrawMeshBox(x0, y0, z0, x1, y1, deck, 3, 4, 5, MaterialSurface::Metal);
		if (deck >= z1) return;
		if (model.kind == IsometricAssetKind::Ship && x1 - x0 > 3 && y1 - y0 > 3) {
			DrawMeshBox(x0, y0, deck, x1, y1, std::min(deck + 1, z1), body, body, 35);
			if (deck + 1 < z1) DrawMeshBox(x0+1,y0+1,deck+1,x1-1,y1-1,z1,11,12,13,MaterialSurface::Metal);
		} else {
			DrawMeshBox(x0, y0, deck, x1, y1, z1, body, body, body, MaterialSurface::Metal);
			windows(deck + 1, z1 - 1, 18, 3);
		}
		return;
	}
	if (model.kind == IsometricAssetKind::Industry) {
		const auto form=static_cast<IsometricIndustryForm>(model.direction);
		const int w=x1-x0,d=y1-y0,h=z1-z0;
		/* Distinct silhouettes are selected by the native industry type,
		 * with every component contained in the original sorting bounds. */
		if(detail && w>=6 && d>=6 && h>=5) {
			const int base=z0+1;
			auto box=[&](int a,int b,int c,int e,int f,int g,uint8_t col,MaterialSurface m) {
				if(e>a && f>b && g>c)DrawMeshBox(a,b,c,e,f,g,col-1,col,col+1,m,m);
			};
			auto tank=[&](int a,int b,int e,int f,int low,int high,uint8_t col) {
				if(e<=a || f<=b || high<=low)return;
				const auto bottom=MeshRing(a,b,e,f,low);
				const auto top=MeshRing(a,b,e,f,high);
				DrawMeshRingSides(bottom,top,col,MaterialSurface::Metal);
				DrawMeshRingTop(top,{(a+e)/2,(b+f)/2,high},col+1,MaterialSurface::Metal);
			};
			switch(form) {
				case IsometricIndustryForm::Refinery:
				case IsometricIndustryForm::Water: {
					box(x0,y0,z0,x1,y1,base,8,MaterialSurface::Concrete);
					if(form==IsometricIndustryForm::Water && h>=9) {
						box(x-1,y-1,base,x+1,y+1,z1-3,8,MaterialSurface::Concrete);
						tank(x0+1,y0+1,x1-1,y1-1,z1-3,z1,11);
					} else if(w>=10) {
						tank(x0+1,y0+1,x-1,y1-1,base,z1,10);
						tank(x+1,y0+1,x1-1,y1-1,base,z1-1,9);
					} else tank(x0+1,y0+1,x1-1,y1-1,base,z1,10);
					return;
				}
				case IsometricIndustryForm::Mine: {
					const int roof=z0+std::max(2,h/3);
					box(x0,y0,z0,x1,y1,roof,8,MaterialSurface::Stone);
					box(x0+1,y0+1,roof,x1-1,y1-1,z1,7,MaterialSurface::Metal);
					/* Dark portal cutout appearance on the front of the headhouse. */
					DrawMeshFace(std::array{MeshVertex{x-1,y1-1,roof},MeshVertex{x+1,y1-1,roof},MeshVertex{x+1,y1-1,z1-1},MeshVertex{x-1,y1-1,z1-1}},2,MaterialSurface::Solid);
					return;
				}
				case IsometricIndustryForm::Power: {
					const int roof=z0+std::max(2,h/2);
					box(x0,y0,z0,x1,y1,roof,75,MaterialSurface::Brick);
					tank(x0+1,y0+1,x0+3,y0+3,roof,z1,73);
					if(w>=8)tank(x1-3,y0+1,x1-1,y0+3,roof,z1-1,73);
					box(x,y,roof,x1-1,y1-1,std::min(z1,roof+2),8,MaterialSurface::Metal);
					windows(z0+1,std::min(z0+3,roof),18,4);
					return;
				}
				case IsometricIndustryForm::Timber:
				case IsometricIndustryForm::Farm: {
					const int roof=z1-2;
					box(x0,y0,z0,x1,y1,roof,form==IsometricIndustryForm::Timber?35:75,form==IsometricIndustryForm::Timber?MaterialSurface::Wood:MaterialSurface::Brick);
					DrawMeshFace(std::array{MeshVertex{x0,y0,roof},MeshVertex{x1,y0,roof},MeshVertex{x1,y,z1},MeshVertex{x0,y,z1}},74,MaterialSurface::Roof);
					DrawMeshFace(std::array{MeshVertex{x0,y,z1},MeshVertex{x1,y,z1},MeshVertex{x1,y1,roof},MeshVertex{x0,y1,roof}},75,MaterialSurface::Roof);
					DrawMeshFace(std::array{MeshVertex{x1,y0,roof},MeshVertex{x1,y1,roof},MeshVertex{x1,y,z1}},35,MaterialSurface::Wood);
					windows(z0+1,std::min(z0+3,roof),18,4);
					return;
				}
				case IsometricIndustryForm::Civic: {
					const int cornice=z1-1;
					box(x0,y0,z0,x1,y1,cornice,36,MaterialSurface::Stone);
					box(x0,y0,cornice,x1,y1,z1,10,MaterialSurface::Concrete);
					for(int floor=z0+2;floor+2<cornice;floor+=4)windows(floor,floor+2,19,3);
					return;
				}
				default:break;
			}
		}
		const bool chimney = form!=IsometricIndustryForm::Factory && model.material % 3 == 0 && z1 - z0 >= 8 && x1 - x0 >= 6 && y1 - y0 >= 6;
		const int roof = std::max(z0 + 1, z1 - (chimney ? 4 : 2));
		const bool masonry = model.material % 2 == 0;
		const uint8_t wall = masonry ? 75 : 8;
		DrawMeshBox(x0,y0,z0,x1,y1,roof,wall-1,wall,wall+1,masonry ? MaterialSurface::Brick : MaterialSurface::Metal,MaterialSurface::Metal);
		windows(z0+2,std::min(z0+5,roof),18,4);
		if (chimney) {
			if(detail) {
				DrawMeshBevel(x0+1,y0+1,roof,x0+4,y0+4,z1-1,75,MaterialSurface::Brick);
				DrawMeshBox(x0+1,y0+1,z1-1,x0+4,y0+4,z1,5,6,3,MaterialSurface::Metal);
			} else DrawMeshBox(x0+1,y0+1,roof,x0+3,y0+3,z1,73,75,3,MaterialSurface::Brick);
		} else if (roof < z1) {
			if(detail && x1-x0>=6 && y1-y0>=6) {
				if(form==IsometricIndustryForm::Factory || model.material%3==1) {
					/* Three sawtooth roof bays, each with an illuminated-facing clerestory. */
					for(int u=x0;u<x1;u+=4) {
						const int end=std::min(x1,u+4);
						const MeshVertex a{u,y0,roof},b{end,y0,z1},c{end,y1,z1},d{u,y1,roof};
						DrawMeshFace(std::array{a,b,c,d},8,MaterialSurface::Metal);
						DrawMeshFace(std::array{d,c,MeshVertex{end,y1,roof}},wall,MaterialSurface::Brick);
						DrawMeshFace(std::array{MeshVertex{end,y0,roof},MeshVertex{end,y1,roof},c,b},19,MaterialSurface::Glass);
					}
				} else {
					DrawMeshBevel(x0+1,y0+1,roof,x1-1,y1-1,z1,8,MaterialSurface::Metal);
				}
			} else DrawMeshBox(x0,y0,roof,x1,y1,z1,5,6,8,MaterialSurface::Metal,MaterialSurface::Metal);
		}
		return;
	}

	const uint8_t wall = static_cast<uint8_t>(35 + model.material % 3);
	const bool pitched = z1 - z0 <= 24 && z1 - z0 >= 8 && x1 - x0 >= 5 && y1 - y0 >= 5 && (!detail || model.material%4!=0);
	const int eaves = pitched ? z1 - 4 : z1;
	DrawMeshBox(x0, y0, z0, x1, y1, eaves, wall - 2, wall - 1, wall, MaterialSurface::Brick, MaterialSurface::Roof);
	for (int floor = z0 + 2; floor + 2 < eaves; floor += 5) windows(floor, floor + 2, 19, 4);
	if(detail && eaves-z0>=5 && x1-x0>=5 && y1-y0>=5) {
		/* Stone plinth and front door; coplanar trim follows walls, never
		 * extends beyond authoritative footprint. */
		DrawMeshFace(std::array{MeshVertex{x1,y0,z0},MeshVertex{x1,y1,z0},MeshVertex{x1,y1,z0+1},MeshVertex{x1,y0,z0+1}},8,MaterialSurface::Stone);
		DrawMeshFace(std::array{MeshVertex{x0,y1,z0},MeshVertex{x1,y1,z0},MeshVertex{x1,y1,z0+1},MeshVertex{x0,y1,z0+1}},9,MaterialSurface::Stone);
		DrawMeshFace(std::array{MeshVertex{x-1,y1,z0},MeshVertex{x+1,y1,z0},MeshVertex{x+1,y1,z0+3},MeshVertex{x-1,y1,z0+3}},34,MaterialSurface::Wood);
		for(int floor=z0+4;floor<eaves;floor+=5) {
			DrawMeshFace(std::array{MeshVertex{x1,y0,floor},MeshVertex{x1,y1,floor},MeshVertex{x1,y1,floor+1},MeshVertex{x1,y0,floor+1}},wall-1,MaterialSurface::Concrete);
		}
	}
	if (pitched) {
		const MeshVertex a{x0, y0, eaves}, b{x1, y0, eaves}, c{x1, y1, eaves}, d{x0, y1, eaves};
		const MeshVertex r0{x0, y, z1}, r1{x1, y, z1};
		const uint8_t roof = static_cast<uint8_t>(73 + model.material % 3);
		DrawMeshFace(std::array{a, b, r1, r0}, roof - 1, MaterialSurface::Roof);
		DrawMeshFace(std::array{b, c, r1}, wall - 1, MaterialSurface::Brick);
		DrawMeshFace(std::array{c, d, r0, r1}, roof, MaterialSurface::Roof);
		if(_mesh_shadow_capture!=nullptr)DrawMeshFace(std::array{d,a,r0},wall-1,MaterialSurface::Brick);
		if(detail) DrawMeshFace(std::array{MeshVertex{x0,y,z1},MeshVertex{x1,y,z1},MeshVertex{x1,y+1,z1-1},MeshVertex{x0,y+1,z1-1}},roof-2,MaterialSurface::Roof);
	}
}

/** Ground-projected, clipped convex silhouettes. Shadows are composited before
 * parent objects so they never cover vehicles, bridges or other models. */
static void DrawIsometricShadows()
{
	if (_vd.isometric_casters.empty()) return;
	const auto light = GetIsometricLighting();
	const ZoomLevel zoom = _cur_dpi->zoom;
	DrawPixelInfo dp = *_cur_dpi;
	dp.left = UnScaleByZoom(dp.left, zoom);
	dp.top = UnScaleByZoom(dp.top, zoom);
	dp.width = UnScaleByZoom(dp.width, zoom);
	dp.height = UnScaleByZoom(dp.height, zoom);
	dp.zoom = ZoomLevel::Min;
	AutoRestoreBackup dpi_backup(_cur_dpi, &dp);

	const int max_x = static_cast<int>(Map::MaxX()) * TILE_SIZE - 1;
	const int max_y = static_cast<int>(Map::MaxY()) * TILE_SIZE - 1;
	if (max_x < 0 || max_y < 0) return;
	auto project_ground = [=](int x, int y) {
		x = std::clamp(x, 0, max_x);
		y = std::clamp(y, 0, max_y);
		const auto p = RemapCoords(x, y, GetSlopePixelZ(x, y, true));
		return Point{UnScaleByZoom(p.x, zoom), UnScaleByZoom(p.y, zoom)};
	};
	auto cross = [](Point a, Point b, Point c) {
		return static_cast<int64_t>(b.x - a.x) * (c.y - a.y) - static_cast<int64_t>(b.y - a.y) * (c.x - a.x);
	};

	for (const auto &caster : _vd.isometric_casters) {
		/* A tight ambient contact shadow gives grounded objects depth even at noon.
		 * Sample the ground at each corner, retaining native terrain alignment. */
		const int cx=(caster.x0+caster.x1)/2,cy=(caster.y0+caster.y1)/2;
		const bool tree=caster.shape==IsometricCasterShape::Conifer || caster.shape==IsometricCasterShape::Broadleaf;
		const int bx0=tree?cx-1:caster.x0,by0=tree?cy-1:caster.y0;
		const int bx1=tree?cx+1:caster.x1,by1=tree?cy+1:caster.y1;
		if (IsometricDepthEnabled()) {
			const std::array<Point,4> contact{
				project_ground(bx0-1,by0-1),project_ground(bx1+1,by0-1),
				project_ground(bx1+1,by1+1),project_ground(bx0-1,by1+1)};
			GfxFillPolygon(contact,PALETTE_TO_TRANSPARENT,FillRectMode::Recolour);
		}
		if (light.sunlight <= 0.12) continue;
		/* Shape-aware convex shadow silhouettes: trunk/crown, roof ridge,
		 * or beveled rock instead of a full-height rectangular extrusion. */
		const int raw_height=caster.z1-caster.z0;
		const int extra=caster.shape==IsometricCasterShape::Rock?0:IsometricExtraHeight(caster.z1,caster.z0);
		const int height=std::min(raw_height+extra,2*static_cast<int>(TILE_SIZE));
		const int dx=static_cast<int>(std::lround(height*light.shadow_x));
		const int dy=static_cast<int>(std::lround(height*light.shadow_y));
		if(dx==0 && dy==0)continue;
		std::array<Point,16> points{};
		size_t count=0;
		auto add=[&](int x,int y,double relative) {
			points[count++]=project_ground(x+static_cast<int>(std::lround(dx*relative)),y+static_cast<int>(std::lround(dy*relative)));
		};
		auto rect=[&](int x0,int y0,int x1,int y1,double relative) {
			add(x0,y0,relative);add(x1,y0,relative);add(x1,y1,relative);add(x0,y1,relative);
		};
		rect(bx0,by0,bx1,by1,0);
		if(tree) {
			const double crown=caster.shape==IsometricCasterShape::Conifer?0.34:0.66;
			rect(caster.x0,caster.y0,caster.x1,caster.y1,crown);
			if(caster.shape==IsometricCasterShape::Broadleaf)rect(caster.x0+1,caster.y0+1,caster.x1-1,caster.y1-1,0.86);
			add(cx,cy,1);
		} else if(caster.shape==IsometricCasterShape::PitchedRoof) {
			const double eave=std::max(0.0,1.0-4.0/std::max(1,raw_height));
			rect(caster.x0,caster.y0,caster.x1,caster.y1,eave);
			add(caster.x0,cy,1);add(caster.x1,cy,1);
		} else if(caster.shape==IsometricCasterShape::Rock) {
			add(cx,cy,1);
		} else {
			rect(caster.x0,caster.y0,caster.x1,caster.y1,1);
		}
		std::sort(points.begin(),points.begin()+count,[](Point a,Point b){return a.x<b.x||(a.x==b.x&&a.y<b.y);});
		std::array<Point,32> hull{};
		size_t n=0;
		for(size_t i=0;i<count;++i) {
			const auto p=points[i];
			while(n>=2 && cross(hull[n-2],hull[n-1],p)<=0)--n;
			hull[n++]=p;
		}
		const size_t lower=n;
		for(int i=static_cast<int>(count)-2;i>=0;--i) {
			const auto p=points[i];
			while(n>lower && cross(hull[n-2],hull[n-1],p)<=0)--n;
			hull[n++]=p;
		}
		if (n > 3) GfxFillPolygon(std::span<const Point>(hull.data(), n - 1), PALETTE_TO_TRANSPARENT, FillRectMode::Recolour);
	}
}

/** Bounded ground-space light pools. Run after the shadow pass, before
 * sorted objects, so a car or building can occlude the illuminated ground.
 * Native RGB spans also clear the palette animation tags for changed pixels. */
static void DrawIsometricLampPools()
{
	if(_vd.isometric_lamps.empty() || !IsometricNightLightsEnabled())return;
	auto *blitter=BlitterFactory::GetCurrentBlitter();
	if(blitter->GetScreenDepth()!=32)return;
	const ZoomLevel zoom=_cur_dpi->zoom;
	const int width=UnScaleByZoom(_cur_dpi->width,zoom),height=UnScaleByZoom(_cur_dpi->height,zoom);
	const int rx=std::max(1,UnScaleByZoom(12*ZOOM_BASE,zoom));
	const int ry=std::max(1,rx/2);
	if(width<=0 || height<=0)return;
	const int left=UnScaleByZoom(_cur_dpi->left,zoom),top=UnScaleByZoom(_cur_dpi->top,zoom);
	const double strength=std::clamp((0.12-GetIsometricLighting().sunlight)*2.5,0.0,1.0);
	std::vector<Colour> row;
	row.reserve(2*rx+1);
	for(const auto &lamp:_vd.isometric_lamps) {
		const Point p=RemapCoords(lamp.x,lamp.y,lamp.z);
		const int cx=UnScaleByZoom(p.x,zoom)-left,cy=UnScaleByZoom(p.y,zoom)-top;
		for(int y=std::max(0,cy-ry);y<std::min(height,cy+ry+1);++y) {
			const double v=double(y-cy)/ry;
			const int radius=static_cast<int>(std::floor(rx*std::sqrt(std::max(0.0,1-v*v))));
			const int a=std::max(0,cx-radius),b=std::min(width,cx+radius+1);
			if(b<=a)continue;
			void *dst=blitter->MoveTo(_cur_dpi->dst_ptr,a,y);
			const auto *src=static_cast<const Colour *>(dst);
			row.clear();
			for(int x=a;x<b;++x) {
				const double u=double(x-cx)/rx;
				const double t=std::max(0.0,1-u*u-v*v);
				const double s=t*t*strength;
				const Colour old=src[x-a];
				auto add=[&](uint8_t ch,int amount){return static_cast<uint8_t>(std::min(255,int(ch)+static_cast<int>(amount*s)));};
				row.emplace_back(add(old.r,132),add(old.g,103),add(old.b,30));
			}
			blitter->CopyMaterialSpan(dst,row.data(),b-a);
		}
	}
}

/** Colour-grade only the world buffer; labels and overlays are drawn later. */
static void ApplyIsometricWorldLighting()
{
	if (!IsometricMeshEnabled()) return;
	const auto light = GetIsometricLighting();
	if (light.red == 255 && light.green == 255 && light.blue == 255) return;
	const int width = UnScaleByZoom(_cur_dpi->width, _cur_dpi->zoom);
	const int height = UnScaleByZoom(_cur_dpi->height, _cur_dpi->zoom);
	if (width <= 0 || height <= 0) return;
	auto *blitter = BlitterFactory::GetCurrentBlitter();
	if (blitter->GetScreenDepth() == 8) {
		/* Palette-only video uses its native darkening map as a compatibility path. */
		const int passes = light.red < 120 ? 2 : light.red < 205 ? 1 : 0;
		for (int i = 0; i < passes; ++i) blitter->DrawColourMappingRect(_cur_dpi->dst_ptr, width, height, PALETTE_TO_TRANSPARENT);
	} else {
		blitter->ApplyViewportLighting(_cur_dpi->dst_ptr, width, height, light.red, light.green, light.blue);
	}
}

static void ViewportDrawTileSprites(const TileSpriteToDrawVector *tstdv)
{
	for (const TileSpriteToDraw &ts : *tstdv) {
		if (ts.mesh) {
			DrawIsometricGround(ts);
		} else {
			FlushIsometricGpu();
			DrawSpriteViewport(ts.image, ts.pal, ts.x, ts.y, ts.sub);
		}
	}
}

/**
 * Sort parent sprites pointer array replicating the way original sorter did it.
 * @param psdv The sprites to sort.
 */
static void ViewportSortParentSprites(ParentSpriteToSortVector *psdv)
{
	if (psdv->size() < 2) return;

	/* We rely on sprites being, for the most part, already ordered.
	 * So we don't need to move many of them and can keep track of their
	 * order efficiently by using stack. We always move sprites to the front
	 * of the current position, i.e. to the top of the stack.
	 * Also use special constants to indicate sorting state without
	 * adding extra fields to ParentSpriteToDraw structure.
	 */
	const uint32_t ORDER_COMPARED = UINT32_MAX; // Sprite was compared but we still need to compare the ones preceding it
	const uint32_t ORDER_RETURNED = UINT32_MAX - 1; // Mark sorted sprite in case there are other occurrences of it in the stack
	std::stack<ParentSpriteToDraw *> sprite_order;
	uint32_t next_order = 0;

	std::forward_list<std::pair<int64_t, ParentSpriteToDraw *>> sprite_list;  // We store sprites in a list sorted by xmin+ymin

	/* Initialize sprite list and order. */
	for (auto p = psdv->rbegin(); p != psdv->rend(); p++) {
		sprite_list.emplace_front((*p)->xmin + (*p)->ymin, *p);
		sprite_order.push(*p);
		(*p)->order = next_order++;
	}

	sprite_list.sort();

	std::vector<ParentSpriteToDraw *> preceding;  // Temporarily stores sprites that precede current and their position in the list
	auto preceding_prev = sprite_list.begin(); // Store iterator in case we need to delete a single preceding sprite
	auto out = psdv->begin();  // Iterator to output sorted sprites

	while (!sprite_order.empty()) {

		auto s = sprite_order.top();
		sprite_order.pop();

		/* Sprite is already sorted, ignore it. */
		if (s->order == ORDER_RETURNED) continue;

		/* Sprite was already compared, just need to output it. */
		if (s->order == ORDER_COMPARED) {
			*(out++) = s;
			s->order = ORDER_RETURNED;
			continue;
		}

		preceding.clear();

		/* We only need sprites with xmin <= s->xmax && ymin <= s->ymax && zmin <= s->zmax
		 * So by iterating sprites with xmin + ymin <= s->xmax + s->ymax
		 * we get all we need and some more that we filter out later.
		 * We don't include zmin into the sum as there are usually more neighbours on x and y than z
		 * so including it will actually increase the amount of false positives.
		 * Also min coordinates can be > max so using max(xmin, xmax) + max(ymin, ymax)
		 * to ensure that we iterate the current sprite as we need to remove it from the list.
		 */
		auto ssum = std::max(s->xmax, s->xmin) + std::max(s->ymax, s->ymin);
		auto prev = sprite_list.before_begin();
		auto x = sprite_list.begin();
		while (x != sprite_list.end() && x->first <= ssum) {
			auto p = x->second;
			if (p == s) {
				/* We found the current sprite, remove it and move on. */
				x = sprite_list.erase_after(prev);
				continue;
			}

			auto p_prev = prev;
			prev = x++;

			if (s->xmax < p->xmin || s->ymax < p->ymin || s->zmax < p->zmin) continue;
			if (s->xmin <= p->xmax && // overlap in X?
					s->ymin <= p->ymax && // overlap in Y?
					s->zmin <= p->zmax) { // overlap in Z?
				if (s->xmin + s->xmax + s->ymin + s->ymax + s->zmin + s->zmax <=
						p->xmin + p->xmax + p->ymin + p->ymax + p->zmin + p->zmax) {
					continue;
				}
			}
			preceding.push_back(p);
			preceding_prev = p_prev;
		}

		if (preceding.empty()) {
			/* No preceding sprites, add current one to the output */
			*(out++) = s;
			s->order = ORDER_RETURNED;
			continue;
		}

		/* Optimization for the case when we only have 1 sprite to move. */
		if (preceding.size() == 1) {
			auto p = preceding[0];
			/* We can only output the preceding sprite if there can't be any other sprites preceding it. */
			if (p->xmax <= s->xmax && p->ymax <= s->ymax && p->zmax <= s->zmax) {
				p->order = ORDER_RETURNED;
				s->order = ORDER_RETURNED;
				sprite_list.erase_after(preceding_prev);
				*(out++) = p;
				*(out++) = s;
				continue;
			}
		}

		/* Sort all preceding sprites by order and assign new orders in reverse (as original sorter did). */
		std::sort(preceding.begin(), preceding.end(), [](const ParentSpriteToDraw *a, const ParentSpriteToDraw *b) {
			return a->order > b->order;
		});

		s->order = ORDER_COMPARED;
		sprite_order.push(s);  // Still need to output so push it back for now

		for (auto p: preceding) {
			p->order = next_order++;
			sprite_order.push(p);
		}
	}
}


static void ViewportDrawParentSprites(const ParentSpriteToSortVector *psd, const ChildScreenSpriteToDrawVector *csstdv)
{
	for (const ParentSpriteToDraw *ps : *psd) {
		if (ps->image != SPR_EMPTY_BOUNDING_BOX) {
			FlushIsometricGpu();
			DrawSpriteViewport(ps->image, ps->pal, ps->x, ps->y, ps->sub);
		} else {
			const size_t index = static_cast<size_t>(ps - _vd.parent_sprites_to_draw.data());
			const auto it = std::lower_bound(_vd.isometric_models.begin(), _vd.isometric_models.end(), index,
				[](const IsometricModel &model, size_t i) { return model.parent_index < i; });
			if (it != _vd.isometric_models.end() && it->parent_index == index) DrawIsometricModel(*ps, *it);
		}

		int child_idx = ps->first_child;
		if (child_idx>=0) FlushIsometricGpu();
		while (child_idx >= 0) {
			const ChildScreenSpriteToDraw *cs = &(*csstdv)[child_idx];
			child_idx = cs->next;
			if (cs->relative) {
				DrawSpriteViewport(cs->image, cs->pal, ps->left + cs->x, ps->top + cs->y, cs->sub);
			} else {
				DrawSpriteViewport(cs->image, cs->pal, ps->x + cs->x, ps->y + cs->y, cs->sub);
			}
		}
	}
}

/**
 * Draws the bounding boxes of all ParentSprites
 * @param psd Array of ParentSprites
 */
static void ViewportDrawBoundingBoxes(const ParentSpriteToSortVector *psd)
{
	for (const ParentSpriteToDraw *ps : *psd) {
		Point pt1 = RemapCoords(ps->xmax + 1, ps->ymax + 1, ps->zmax + 1); // top front corner
		Point pt2 = RemapCoords(ps->xmin    , ps->ymax + 1, ps->zmax + 1); // top left corner
		Point pt3 = RemapCoords(ps->xmax + 1, ps->ymin    , ps->zmax + 1); // top right corner
		Point pt4 = RemapCoords(ps->xmax + 1, ps->ymax + 1, ps->zmin    ); // bottom front corner

		DrawBox(        pt1.x,         pt1.y,
		        pt2.x - pt1.x, pt2.y - pt1.y,
		        pt3.x - pt1.x, pt3.y - pt1.y,
		        pt4.x - pt1.x, pt4.y - pt1.y);
	}
}

/**
 * Draw/colour the blocks that have been redrawn.
 */
static void ViewportDrawDirtyBlocks()
{
	Blitter *blitter = BlitterFactory::GetCurrentBlitter();
	const DrawPixelInfo *dpi = _cur_dpi;
	void *dst;
	int right =  UnScaleByZoom(dpi->width,  dpi->zoom);
	int bottom = UnScaleByZoom(dpi->height, dpi->zoom);

	PixelColour colour = _string_colourmap[_dirty_block_colour & 0xF];

	dst = dpi->dst_ptr;

	uint8_t bo = UnScaleByZoom(dpi->left + dpi->top, dpi->zoom) & 1;
	do {
		for (int i = (bo ^= 1); i < right; i += 2) blitter->SetPixel(dst, i, 0, colour);
		dst = blitter->MoveTo(dst, 0, 1);
	} while (--bottom > 0);
}

static void ViewportDrawStrings(ZoomLevel zoom, const StringSpriteToDrawVector *sstdv)
{
	for (const StringSpriteToDraw &ss : *sstdv) {
		bool small = ss.flags.Test(ViewportStringFlag::Small);
		int w = ss.width;
		int x = UnScaleByZoom(ss.x, zoom);
		int y = UnScaleByZoom(ss.y, zoom);
		int h = WidgetDimensions::scaled.fullbevel.top + GetCharacterHeight(small ? FontSize::Small : FontSize::Normal) + WidgetDimensions::scaled.fullbevel.bottom;

		ExtendedTextColour colour{TextColour::White};
		if (ss.flags.Test(ViewportStringFlag::ColourRect)) {
			if (ss.colour != Colours::Invalid) DrawFrameRect(x, y, x + w - 1, y + h - 1, ss.colour, {});
			colour = TextColour::Black;
		} else if (ss.flags.Test(ViewportStringFlag::TransparentRect)) {
			DrawFrameRect(x, y, x + w - 1, y + h - 1, ss.colour, FrameFlag::Transparent);
		}

		if (ss.flags.Test(ViewportStringFlag::TextColour)) {
			if (ss.colour != Colours::Invalid) colour = ExtendedTextColour{GetColourGradient(ss.colour, Shade::Lighter)};
		}

		int left = x + WidgetDimensions::scaled.fullbevel.left;
		int right = x + w - 1 - WidgetDimensions::scaled.fullbevel.right;
		int top = y + WidgetDimensions::scaled.fullbevel.top;

		int shadow_offset = 0;
		if (small && ss.flags.Test(ViewportStringFlag::Shadow)) {
			/* Shadow needs to be shifted 1 pixel. */
			shadow_offset = WidgetDimensions::scaled.fullbevel.top;
			DrawString(left + shadow_offset, right + shadow_offset, top, ss.string, TextColour::Black, AlignmentH::Centre, false, FontSize::Small);
		}

		DrawString(left, right, top - shadow_offset, ss.string, colour, AlignmentH::Centre, false, small ? FontSize::Small : FontSize::Normal);
	}
}

void ViewportDoDraw(const Viewport &vp, int left, int top, int right, int bottom)
{
	_vd.dpi.zoom = vp.zoom;
	_mesh_group=0;
	int mask = ScaleByZoom(-1, vp.zoom);

	_vd.combine_sprites = SpriteCombineMode::None;

	_vd.dpi.width = (right - left) & mask;
	_vd.dpi.height = (bottom - top) & mask;
	_vd.dpi.left = left & mask;
	_vd.dpi.top = top & mask;
	_vd.dpi.pitch = _cur_dpi->pitch;
	_vd.last_child = LAST_CHILD_NONE;

	int x = UnScaleByZoom(_vd.dpi.left - (vp.virtual_left & mask), vp.zoom) + vp.left;
	int y = UnScaleByZoom(_vd.dpi.top - (vp.virtual_top & mask), vp.zoom) + vp.top;

	_vd.dpi.dst_ptr = BlitterFactory::GetCurrentBlitter()->MoveTo(_cur_dpi->dst_ptr, x - _cur_dpi->left, y - _cur_dpi->top);
	AutoRestoreBackup dpi_backup(_cur_dpi, &_vd.dpi);

	ViewportAddLandscape();
	ViewportAddVehicles(&_vd.dpi);
	PrepareViewportShadowMap();

	ViewportAddKdtreeSigns(&_vd.dpi);

	DrawTextEffects(&_vd.dpi);

	if (!_vd.tile_sprites_to_draw.empty()) ViewportDrawTileSprites(&_vd.tile_sprites_to_draw);
	FlushIsometricGpu();
	DrawIsometricShadows();
	DrawIsometricLampPools();

	for (auto &psd : _vd.parent_sprites_to_draw) {
		_vd.parent_sprites_to_sort.push_back(&psd);
	}

	_vp_sprite_sorter(&_vd.parent_sprites_to_sort);
	ViewportDrawParentSprites(&_vd.parent_sprites_to_sort, &_vd.child_screen_sprites_to_draw);
	FlushIsometricGpu();
	ApplyIsometricWorldLighting();

	if (_draw_bounding_boxes) ViewportDrawBoundingBoxes(&_vd.parent_sprites_to_sort);
	if (_draw_dirty_blocks) ViewportDrawDirtyBlocks();

	DrawPixelInfo dp = _vd.dpi;
	ZoomLevel zoom = _vd.dpi.zoom;
	dp.zoom = ZoomLevel::Min;
	dp.width = UnScaleByZoom(dp.width, zoom);
	dp.height = UnScaleByZoom(dp.height, zoom);
	AutoRestoreBackup cur_dpi(_cur_dpi, &dp);

	if (vp.overlay != nullptr && vp.overlay->GetCargoMask().Any() && vp.overlay->GetCompanyMask().Any()) {
		/* translate to window coordinates */
		dp.left = x;
		dp.top = y;
		vp.overlay->Draw(&dp);
	}

	if (!_vd.string_sprites_to_draw.empty()) {
		/* translate to world coordinates */
		dp.left = UnScaleByZoom(_vd.dpi.left, zoom);
		dp.top = UnScaleByZoom(_vd.dpi.top, zoom);
		ViewportDrawStrings(zoom, &_vd.string_sprites_to_draw);
	}

	_vd.string_sprites_to_draw.clear();
	_vd.tile_sprites_to_draw.clear();
	_vd.isometric_models.clear();
	_vd.isometric_casters.clear();
	_vd.isometric_lamps.clear();
	_vd.parent_sprites_to_draw.clear();
	_vd.parent_sprites_to_sort.clear();
	_vd.child_screen_sprites_to_draw.clear();
}

static inline void ViewportDraw(const Viewport &vp, int left, int top, int right, int bottom)
{
	if (right <= vp.left || bottom <= vp.top) return;

	if (left >= vp.left + vp.width) return;

	if (left < vp.left) left = vp.left;
	if (right > vp.left + vp.width) right = vp.left + vp.width;

	if (top >= vp.top + vp.height) return;

	if (top < vp.top) top = vp.top;
	if (bottom > vp.top + vp.height) bottom = vp.top + vp.height;

	ViewportDoDraw(vp,
		ScaleByZoom(left - vp.left, vp.zoom) + vp.virtual_left,
		ScaleByZoom(top - vp.top, vp.zoom) + vp.virtual_top,
		ScaleByZoom(right - vp.left, vp.zoom) + vp.virtual_left,
		ScaleByZoom(bottom - vp.top, vp.zoom) + vp.virtual_top
	);
}

/**
 * Draw the viewport of this window.
 */
void Window::DrawViewport() const
{
	PerformanceAccumulator framerate(PerformanceElement::ViewportDrawing);

	DrawPixelInfo *dpi = _cur_dpi;

	dpi->left += this->left;
	dpi->top += this->top;

	ViewportDraw(*this->viewport, dpi->left, dpi->top, dpi->left + dpi->width, dpi->top + dpi->height);

	dpi->left -= this->left;
	dpi->top -= this->top;
}

/**
 * Ensure that a given viewport has a valid scroll position.
 *
 * There must be a visible piece of the map in the center of the viewport.
 * If there isn't, the viewport will be scrolled to nearest such location.
 *
 * @param vp The viewport.
 * @param[in,out] scroll_x Viewport X scroll.
 * @param[in,out] scroll_y Viewport Y scroll.
 */
static inline void ClampViewportToMap(const Viewport &vp, int *scroll_x, int *scroll_y)
{
	/* Centre of the viewport is hot spot. */
	Point pt = {
		*scroll_x + vp.virtual_width / 2,
		*scroll_y + vp.virtual_height / 2
	};

	/* Find nearest tile that is within borders of the map. */
	bool clamped;
	pt = InverseRemapCoords2(pt.x, pt.y, true, &clamped);

	if (clamped) {
		/* Convert back to viewport coordinates and remove centering. */
		pt = RemapCoords2(pt.x, pt.y);
		*scroll_x = pt.x - vp.virtual_width / 2;
		*scroll_y = pt.y - vp.virtual_height / 2;
	}
}

/**
 * Clamp the smooth scroll to a maximum speed and distance based on time elapsed.
 *
 * Every 30ms, we move 1/4th of the distance, to give a smooth movement experience.
 * But we never go over the max_scroll speed.
 *
 * @param delta_ms Time elapsed since last update.
 * @param delta_hi The distance to move in highest dimension (can't be zero).
 * @param delta_lo The distance to move in lowest dimension.
 * @param[out] delta_hi_clamped The clamped distance to move in highest dimension.
 * @param[out] delta_lo_clamped The clamped distance to move in lowest dimension.
 */
static void ClampSmoothScroll(uint32_t delta_ms, int64_t delta_hi, int64_t delta_lo, int &delta_hi_clamped, int &delta_lo_clamped)
{
	/** A tile is 64 pixels in width at 1x zoom; viewport coordinates are in 4x zoom. */
	constexpr int PIXELS_PER_TILE = TILE_PIXELS * 2 * ZOOM_BASE;

	assert(delta_hi != 0);

	/* Move at most 75% of the distance every 30ms, for a smooth experience */
	int64_t delta_left = delta_hi * std::pow(0.75, delta_ms / 30.0);
	/* Move never more than 16 tiles per 30ms. */
	int max_scroll = Map::ScaleBySize1D(16 * PIXELS_PER_TILE * delta_ms / 30);

	/* We never go over the max_scroll speed. */
	delta_hi_clamped = Clamp(delta_hi - delta_left, -max_scroll, max_scroll);
	/* The lower delta is in ratio of the higher delta, so we keep going straight at the destination. */
	delta_lo_clamped = delta_lo * delta_hi_clamped / delta_hi;

	/* Ensure we always move (delta_hi can't be zero). */
	if (delta_hi_clamped == 0) {
		delta_hi_clamped = delta_hi > 0 ? 1 : -1;
	}
}

/**
 * Update the viewport position being displayed.
 * @param w %Window owning the viewport.
 * @param delta_ms Milliseconds since the last update.
 */
void UpdateViewportPosition(Window *w, uint32_t delta_ms)
{
	ViewportData &vp = *w->viewport;

	if (vp.follow_vehicle != VehicleID::Invalid()) {
		const Vehicle *veh = Vehicle::Get(vp.follow_vehicle)->GetMovingFront();
		Point pt = MapXYZToViewport(vp, veh->x_pos, veh->y_pos, veh->z_pos);

		vp.scrollpos_x = pt.x;
		vp.scrollpos_y = pt.y;
		SetViewportPosition(w, pt.x, pt.y);
	} else {
		/* Ensure the destination location is within the map */
		ClampViewportToMap(vp, &vp.dest_scrollpos_x, &vp.dest_scrollpos_y);

		int delta_x = vp.dest_scrollpos_x - vp.scrollpos_x;
		int delta_y = vp.dest_scrollpos_y - vp.scrollpos_y;

		int current_x = vp.scrollpos_x;
		int current_y = vp.scrollpos_y;

		bool update_overlay = false;
		if (delta_x != 0 || delta_y != 0) {
			if (_settings_client.gui.smooth_scroll) {
				int delta_x_clamped;
				int delta_y_clamped;

				if (abs(delta_x) > abs(delta_y)) {
					ClampSmoothScroll(delta_ms, delta_x, delta_y, delta_x_clamped, delta_y_clamped);
				} else {
					ClampSmoothScroll(delta_ms, delta_y, delta_x, delta_y_clamped, delta_x_clamped);
				}

				vp.scrollpos_x += delta_x_clamped;
				vp.scrollpos_y += delta_y_clamped;
			} else {
				vp.scrollpos_x = vp.dest_scrollpos_x;
				vp.scrollpos_y = vp.dest_scrollpos_y;
			}
			update_overlay = (vp.scrollpos_x == vp.dest_scrollpos_x &&
								vp.scrollpos_y == vp.dest_scrollpos_y);
		}

		ClampViewportToMap(vp, &vp.scrollpos_x, &vp.scrollpos_y);

		/* When moving small amounts around the border we can get stuck, and
		 * not actually move. In those cases, teleport to the destination. */
		if ((delta_x != 0 || delta_y != 0) && current_x == vp.scrollpos_x && current_y == vp.scrollpos_y) {
			vp.scrollpos_x = vp.dest_scrollpos_x;
			vp.scrollpos_y = vp.dest_scrollpos_y;
		}

		SetViewportPosition(w, vp.scrollpos_x, vp.scrollpos_y);
		if (update_overlay) RebuildViewportOverlay(w);
	}
}

/**
 * Marks a viewport as dirty for repaint if it displays (a part of) the area the needs to be repainted.
 * @param vp     The viewport to mark as dirty
 * @param left   Left edge of area to repaint
 * @param top    Top edge of area to repaint
 * @param right  Right edge of area to repaint
 * @param bottom Bottom edge of area to repaint
 * @return true if the viewport contains a dirty block
 * @ingroup dirty
 */
static bool MarkViewportDirty(const Viewport &vp, int left, int top, int right, int bottom)
{
	/* Rounding wrt. zoom-out level */
	right += (1 << to_underlying(vp.zoom)) - 1;
	bottom += (1 << to_underlying(vp.zoom)) - 1;

	right -= vp.virtual_left;
	if (right <= 0) return false;

	bottom -= vp.virtual_top;
	if (bottom <= 0) return false;

	left = std::max(0, left - vp.virtual_left);

	if (left >= vp.virtual_width) return false;

	top = std::max(0, top - vp.virtual_top);

	if (top >= vp.virtual_height) return false;

	AddDirtyBlock(
		UnScaleByZoomLower(left, vp.zoom) + vp.left,
		UnScaleByZoomLower(top, vp.zoom) + vp.top,
		UnScaleByZoom(right, vp.zoom) + vp.left + 1,
		UnScaleByZoom(bottom, vp.zoom) + vp.top + 1
	);

	return true;
}

/**
 * Mark all viewports that display an area as dirty (in need of repaint).
 * @param left   Left   edge of area to repaint. (viewport coordinates, that is wrt. #ZoomLevel::Min)
 * @param top    Top    edge of area to repaint. (viewport coordinates, that is wrt. #ZoomLevel::Min)
 * @param right  Right  edge of area to repaint. (viewport coordinates, that is wrt. #ZoomLevel::Min)
 * @param bottom Bottom edge of area to repaint. (viewport coordinates, that is wrt. #ZoomLevel::Min)
 * @return true if at least one viewport has a dirty block
 * @ingroup dirty
 */
bool MarkAllViewportsDirty(int left, int top, int right, int bottom)
{
	bool dirty = false;

	for (const Window *w : Window::Iterate()) {
		if (w->viewport != nullptr) {
			assert(w->viewport->width != 0);
			if (MarkViewportDirty(*w->viewport, left, top, right, bottom)) dirty = true;
		}
	}

	return dirty;
}

void ConstrainAllViewportsZoom()
{
	for (Window *w : Window::Iterate()) {
		if (w->viewport == nullptr) continue;

		ZoomLevel zoom = Clamp(w->viewport->zoom, _settings_client.gui.zoom_min, _settings_client.gui.zoom_max);
		if (zoom != w->viewport->zoom) {
			while (w->viewport->zoom < zoom) DoZoomInOutWindow(ZOOM_OUT, w);
			while (w->viewport->zoom > zoom) DoZoomInOutWindow(ZOOM_IN, w);
		}
	}
}

/**
 * Mark a tile given by its index dirty for repaint.
 * @param tile The tile to mark dirty.
 * @param bridge_level_offset Height of bridge on tile to also mark dirty. (Height level relative to north corner.)
 * @param tile_height_override Height of the tile (#TileHeight).
 * @ingroup dirty
 */
void MarkTileDirtyByTile(TileIndex tile, int bridge_level_offset, int tile_height_override)
{
	Point pt = RemapCoords(TileX(tile) * TILE_SIZE, TileY(tile) * TILE_SIZE, tile_height_override * TILE_HEIGHT);
	const int pad = IsometricShadowsEnabled(ZoomLevel::Normal) || (IsometricMeshEnabled() && IsometricNightLightsEnabled()) ? SHADOW_PADDING : 0;
	MarkAllViewportsDirty(
			pt.x - MAX_TILE_EXTENT_LEFT - pad,
			pt.y - MAX_TILE_EXTENT_TOP - IsometricDepthPadding() - ZOOM_BASE * TILE_HEIGHT * bridge_level_offset - pad,
			pt.x + MAX_TILE_EXTENT_RIGHT + pad,
			pt.y + MAX_TILE_EXTENT_BOTTOM + pad);
}

/**
 * Marks the selected tiles as dirty.
 *
 * This function marks the selected tiles as dirty for repaint
 *
 * @ingroup dirty
 */
static void SetSelectionTilesDirty()
{
	int x_size = _thd.size.x;
	int y_size = _thd.size.y;

	if (!_thd.diagonal) { // Selecting in a straight rectangle (or a single square)
		int x_start = _thd.pos.x;
		int y_start = _thd.pos.y;

		if (_thd.outersize.x != 0) {
			x_size  += _thd.outersize.x;
			x_start += _thd.offs.x;
			y_size  += _thd.outersize.y;
			y_start += _thd.offs.y;
		}

		x_size -= TILE_SIZE;
		y_size -= TILE_SIZE;

		assert(x_size >= 0);
		assert(y_size >= 0);

		int x_end = Clamp(x_start + x_size, 0, Map::SizeX() * TILE_SIZE - TILE_SIZE);
		int y_end = Clamp(y_start + y_size, 0, Map::SizeY() * TILE_SIZE - TILE_SIZE);

		x_start = Clamp(x_start, 0, Map::SizeX() * TILE_SIZE - TILE_SIZE);
		y_start = Clamp(y_start, 0, Map::SizeY() * TILE_SIZE - TILE_SIZE);

		/* make sure everything is multiple of TILE_SIZE */
		assert((x_end | y_end | x_start | y_start) % TILE_SIZE == 0);

		/* How it works:
		 * Suppose we have to mark dirty rectangle of 3x4 tiles:
		 *   x
		 *  xxx
		 * xxxxx
		 *  xxxxx
		 *   xxx
		 *    x
		 * This algorithm marks dirty columns of tiles, so it is done in 3+4-1 steps:
		 * 1)  x     2)  x
		 *    xxx       Oxx
		 *   Oxxxx     xOxxx
		 *    xxxxx     Oxxxx
		 *     xxx       xxx
		 *      x         x
		 * And so forth...
		 */

		int top_x = x_end; // coordinates of top dirty tile
		int top_y = y_start;
		int bot_x = top_x; // coordinates of bottom dirty tile
		int bot_y = top_y;

		do {
			/* topmost dirty point */
			TileIndex top_tile = TileVirtXY(top_x, top_y);
			Point top = RemapCoords(top_x, top_y, GetTileMaxPixelZ(top_tile));

			/* bottommost point */
			TileIndex bottom_tile = TileVirtXY(bot_x, bot_y);
			Point bot = RemapCoords(bot_x + TILE_SIZE, bot_y + TILE_SIZE, GetTilePixelZ(bottom_tile)); // bottommost point

			/* the 'x' coordinate of 'top' and 'bot' is the same (and always in the same distance from tile middle),
			 * tile height/slope affects only the 'y' on-screen coordinate! */

			int l = top.x - TILE_PIXELS * ZOOM_BASE; // 'x' coordinate of left   side of the dirty rectangle
			int t = top.y;                               // 'y' coordinate of top    side of the dirty rectangle
			int r = top.x + TILE_PIXELS * ZOOM_BASE; // 'x' coordinate of right  side of the dirty rectangle
			int b = bot.y;                               // 'y' coordinate of bottom side of the dirty rectangle

			static const int OVERLAY_WIDTH = 4 * ZOOM_BASE; // part of selection sprites is drawn outside the selected area (in particular: terraforming)

			/* For halftile foundations on SLOPE_STEEP_S the sprite extents some more towards the top */
			MarkAllViewportsDirty(l - OVERLAY_WIDTH, t - OVERLAY_WIDTH - TILE_HEIGHT * ZOOM_BASE, r + OVERLAY_WIDTH, b + OVERLAY_WIDTH);

			/* haven't we reached the topmost tile yet? */
			if (top_x != x_start) {
				top_x -= TILE_SIZE;
			} else {
				top_y += TILE_SIZE;
			}

			/* the way the bottom tile changes is different when we reach the bottommost tile */
			if (bot_y != y_end) {
				bot_y += TILE_SIZE;
			} else {
				bot_x -= TILE_SIZE;
			}
		} while (bot_x >= top_x);
	} else { // Selecting in a 45 degrees rotated (diagonal) rectangle.
		/* a_size, b_size describe a rectangle with rotated coordinates */
		int a_size = x_size + y_size, b_size = x_size - y_size;

		int interval_a = a_size < 0 ? -(int)TILE_SIZE : (int)TILE_SIZE;
		int interval_b = b_size < 0 ? -(int)TILE_SIZE : (int)TILE_SIZE;

		for (int a = -interval_a; a != a_size + interval_a; a += interval_a) {
			for (int b = -interval_b; b != b_size + interval_b; b += interval_b) {
				uint x = (_thd.pos.x + (a + b) / 2) / TILE_SIZE;
				uint y = (_thd.pos.y + (a - b) / 2) / TILE_SIZE;

				if (x < Map::MaxX() && y < Map::MaxY()) {
					MarkTileDirtyByTile(TileXY(x, y));
				}
			}
		}
	}
}


void SetSelectionRed(bool b)
{
	_thd.make_square_red = b;
	SetSelectionTilesDirty();
}

/**
 * Test whether a sign is below the mouse
 * @param vp the clicked viewport
 * @param x X position of click
 * @param y Y position of click
 * @param sign the sign to check
 * @return true if the sign was hit
 */
static bool CheckClickOnViewportSign(const Viewport &vp, int x, int y, const ViewportSign *sign)
{
	bool small = (vp.zoom >= ZoomLevel::Out4x);
	int sign_half_width = ScaleByZoom((small ? sign->width_small : sign->width_normal) / 2, vp.zoom);
	int sign_height = ScaleByZoom(WidgetDimensions::scaled.fullbevel.top + GetCharacterHeight(small ? FontSize::Small : FontSize::Normal) + WidgetDimensions::scaled.fullbevel.bottom, vp.zoom);

	return y >= sign->top && y < sign->top + sign_height &&
			x >= sign->center - sign_half_width && x < sign->center + sign_half_width;
}


/**
 * Check whether any viewport sign was clicked, and dispatch the click.
 * @param vp the clicked viewport
 * @param x X position of click
 * @param y Y position of click
 * @return true if the sign was hit
 */
static bool CheckClickOnViewportSign(const Viewport &vp, int x, int y)
{
	if (_game_mode == GameMode::Menu) return false;

	x = ScaleByZoom(x - vp.left, vp.zoom) + vp.virtual_left;
	y = ScaleByZoom(y - vp.top, vp.zoom) + vp.virtual_top;

	Rect search_rect{ x - 1, y - 1, x + 1, y + 1 };
	search_rect = ExpandRectWithViewportSignMargins(search_rect, vp.zoom);

	bool show_stations = _display_opt.Test(DisplayOption::ShowStationNames) && !IsInvisibilitySet(TransparencyOption::Signs);
	bool show_waypoints = _display_opt.Test(DisplayOption::ShowWaypointNames) && !IsInvisibilitySet(TransparencyOption::Signs);
	bool show_towns = _display_opt.Test(DisplayOption::ShowTownNames);
	bool show_signs = _display_opt.Test(DisplayOption::ShowSigns) && !IsInvisibilitySet(TransparencyOption::Signs);
	bool show_competitors = _display_opt.Test(DisplayOption::ShowCompetitorSigns);

	/* Topmost of each type that was hit */
	BaseStation *st = nullptr, *last_st = nullptr;
	Town *t = nullptr, *last_t = nullptr;
	Sign *si = nullptr, *last_si = nullptr;

	/* See ViewportAddKdtreeSigns() for details on the search logic */
	_viewport_sign_kdtree.FindContained(search_rect.left, search_rect.top, search_rect.right, search_rect.bottom, [&](const ViewportSignKdtreeItem & item) {
		switch (item.type) {
			case ViewportSignKdtreeItem::VKI_STATION: {
				if (!show_stations) break;
				st = BaseStation::Get(std::get<StationID>(item.id));
				if (!show_competitors && _local_company != st->owner && st->owner != OWNER_NONE) break;

				StationFacilities facilities = st->facilities;
				if (facilities.None()) facilities = STATION_FACILITY_GHOST;
				if (!facilities.Any(_facility_display_opt)) break;

				if (CheckClickOnViewportSign(vp, x, y, &st->sign)) last_st = st;
				break;
			}

			case ViewportSignKdtreeItem::VKI_WAYPOINT:
				if (!show_waypoints) break;
				st = BaseStation::Get(std::get<StationID>(item.id));
				if (!show_competitors && _local_company != st->owner && st->owner != OWNER_NONE) break;
				if (CheckClickOnViewportSign(vp, x, y, &st->sign)) last_st = st;
				break;

			case ViewportSignKdtreeItem::VKI_TOWN:
				if (!show_towns) break;
				t = Town::Get(std::get<TownID>(item.id));
				if (CheckClickOnViewportSign(vp, x, y, &t->cache.sign)) last_t = t;
				break;

			case ViewportSignKdtreeItem::VKI_SIGN:
				if (!show_signs) break;
				si = Sign::Get(std::get<SignID>(item.id));
				if (!show_competitors && _local_company != si->owner && si->owner != OWNER_DEITY) break;
				if (CheckClickOnViewportSign(vp, x, y, &si->sign)) last_si = si;
				break;

			default:
				NOT_REACHED();
		}
	});

	/* Select which hit to handle based on priority */
	if (last_st != nullptr) {
		if (Station::IsExpected(last_st)) {
			ShowStationViewWindow(last_st->index);
		} else {
			ShowWaypointWindow(Waypoint::From(last_st));
		}
		return true;
	} else if (last_t != nullptr) {
		ShowTownViewWindow(last_t->index);
		return true;
	} else if (last_si != nullptr) {
		HandleClickOnSign(last_si);
		return true;
	} else {
		return false;
	}
}


ViewportSignKdtreeItem ViewportSignKdtreeItem::MakeStation(StationID id)
{
	ViewportSignKdtreeItem item;
	item.type = VKI_STATION;
	item.id = id;

	const Station *st = Station::Get(id);
	assert(st->sign.kdtree_valid);
	item.center = st->sign.center;
	item.top = st->sign.top;

	/* Assume the sign can be a candidate for drawing, so measure its width */
	_viewport_sign_maxwidth = std::max<int>({_viewport_sign_maxwidth, st->sign.width_normal, st->sign.width_small});

	return item;
}

ViewportSignKdtreeItem ViewportSignKdtreeItem::MakeWaypoint(StationID id)
{
	ViewportSignKdtreeItem item;
	item.type = VKI_WAYPOINT;
	item.id = id;

	const Waypoint *st = Waypoint::Get(id);
	assert(st->sign.kdtree_valid);
	item.center = st->sign.center;
	item.top = st->sign.top;

	/* Assume the sign can be a candidate for drawing, so measure its width */
	_viewport_sign_maxwidth = std::max<int>({_viewport_sign_maxwidth, st->sign.width_normal, st->sign.width_small});

	return item;
}

ViewportSignKdtreeItem ViewportSignKdtreeItem::MakeTown(TownID id)
{
	ViewportSignKdtreeItem item;
	item.type = VKI_TOWN;
	item.id = id;

	const Town *town = Town::Get(id);
	assert(town->cache.sign.kdtree_valid);
	item.center = town->cache.sign.center;
	item.top = town->cache.sign.top;

	/* Assume the sign can be a candidate for drawing, so measure its width */
	_viewport_sign_maxwidth = std::max<int>({_viewport_sign_maxwidth, town->cache.sign.width_normal, town->cache.sign.width_small});

	return item;
}

ViewportSignKdtreeItem ViewportSignKdtreeItem::MakeSign(SignID id)
{
	ViewportSignKdtreeItem item;
	item.type = VKI_SIGN;
	item.id = id;

	const Sign *sign = Sign::Get(id);
	assert(sign->sign.kdtree_valid);
	item.center = sign->sign.center;
	item.top = sign->sign.top;

	/* Assume the sign can be a candidate for drawing, so measure its width */
	_viewport_sign_maxwidth = std::max<int>({_viewport_sign_maxwidth, sign->sign.width_normal, sign->sign.width_small});

	return item;
}

void RebuildViewportKdtree()
{
	/* Reset biggest size sign seen */
	_viewport_sign_maxwidth = 0;

	std::vector<ViewportSignKdtreeItem> items;
	items.reserve(BaseStation::GetNumItems() + Town::GetNumItems() + Sign::GetNumItems());

	for (const Station *st : Station::Iterate()) {
		if (st->sign.kdtree_valid) items.push_back(ViewportSignKdtreeItem::MakeStation(st->index));
	}

	for (const Waypoint *wp : Waypoint::Iterate()) {
		if (wp->sign.kdtree_valid) items.push_back(ViewportSignKdtreeItem::MakeWaypoint(wp->index));
	}

	for (const Town *town : Town::Iterate()) {
		if (town->cache.sign.kdtree_valid) items.push_back(ViewportSignKdtreeItem::MakeTown(town->index));
	}

	for (const Sign *sign : Sign::Iterate()) {
		if (sign->sign.kdtree_valid) items.push_back(ViewportSignKdtreeItem::MakeSign(sign->index));
	}

	_viewport_sign_kdtree.Build(items.begin(), items.end());
}


static bool CheckClickOnLandscape(const Viewport &vp, int x, int y)
{
	Point pt = TranslateXYToTileCoord(vp, x, y);

	if (pt.x != -1) return ClickTile(TileVirtXY(pt.x, pt.y));
	return true;
}

static void PlaceObject()
{
	Point pt;
	Window *w;

	pt = GetTileBelowCursor();
	if (pt.x == -1) return;

	if ((_thd.place_mode & HT_DRAG_MASK) == HT_POINT) {
		pt.x += TILE_SIZE / 2;
		pt.y += TILE_SIZE / 2;
	}

	_tile_fract_coords.x = pt.x & TILE_UNIT_MASK;
	_tile_fract_coords.y = pt.y & TILE_UNIT_MASK;

	w = _thd.GetCallbackWnd();
	if (w != nullptr) w->OnPlaceObject(pt, TileVirtXY(pt.x, pt.y));
}


bool HandleViewportClicked(const Viewport &vp, int x, int y)
{
	const Vehicle *v = CheckClickOnVehicle(vp, x, y);

	if (_thd.place_mode & HT_VEHICLE) {
		if (v != nullptr && VehicleClicked(v)) return true;
	}

	/* Vehicle placement mode already handled above. */
	if ((_thd.place_mode & HT_DRAG_MASK) != HT_NONE) {
		PlaceObject();
		return true;
	}

	if (CheckClickOnViewportSign(vp, x, y)) return true;
	bool result = CheckClickOnLandscape(vp, x, y);

	if (v != nullptr) {
		Debug(Facility::Misc, Severity::Warning, "Vehicle {} (index {}) at {}", v->unitnumber, v->index, fmt::ptr(v));
		if (IsCompanyBuildableVehicleType(v)) {
			v = v->First();
			if (IsCtrlPressed() && v->owner == _local_company) {
				StartStopVehicle(v, true);
			} else {
				ShowVehicleViewWindow(v);
			}
		}
		return true;
	}
	return result;
}

void RebuildViewportOverlay(Window *w)
{
	if (w->viewport->overlay != nullptr &&
			w->viewport->overlay->GetCompanyMask().Any() &&
			w->viewport->overlay->GetCargoMask().Any()) {
		w->viewport->overlay->SetDirty();
		w->SetDirty();
	}
}

/**
 * Scrolls the viewport in a window to a given location.
 * @param x       Desired x location of the map to scroll to (world coordinate).
 * @param y       Desired y location of the map to scroll to (world coordinate).
 * @param z       Desired z location of the map to scroll to (world coordinate). Use \c -1 to scroll to the height of the map at the \a x, \a y location.
 * @param w       %Window containing the viewport.
 * @param instant Jump to the location instead of slowly moving to it.
 * @return Destination of the viewport was changed (to activate other actions when the viewport is already at the desired position).
 */
bool ScrollWindowTo(int x, int y, int z, Window *w, bool instant)
{
	/* The slope cannot be acquired outside of the map, so make sure we are always within the map. */
	if (z == -1) {
		if ( x >= 0 && x <= (int)Map::SizeX() * (int)TILE_SIZE - 1
				&& y >= 0 && y <= (int)Map::SizeY() * (int)TILE_SIZE - 1) {
			z = GetSlopePixelZ(x, y);
		} else {
			z = TileHeightOutsideMap(x / (int)TILE_SIZE, y / (int)TILE_SIZE);
		}
	}

	Point pt = MapXYZToViewport(*w->viewport, x, y, z);
	w->viewport->CancelFollow(*w);

	if (w->viewport->dest_scrollpos_x == pt.x && w->viewport->dest_scrollpos_y == pt.y) return false;

	if (instant) {
		w->viewport->scrollpos_x = pt.x;
		w->viewport->scrollpos_y = pt.y;
		RebuildViewportOverlay(w);
	}

	w->viewport->dest_scrollpos_x = pt.x;
	w->viewport->dest_scrollpos_y = pt.y;
	return true;
}

/**
 * Scrolls the viewport in a window to a given location.
 * @param tile    Desired tile to center on.
 * @param w       %Window containing the viewport.
 * @param instant Jump to the location instead of slowly moving to it.
 * @return Destination of the viewport was changed (to activate other actions when the viewport is already at the desired position).
 */
bool ScrollWindowToTile(TileIndex tile, Window *w, bool instant)
{
	return ScrollWindowTo(TileX(tile) * TILE_SIZE, TileY(tile) * TILE_SIZE, -1, w, instant);
}

/**
 * Scrolls the viewport of the main window to a given location.
 * @param tile    Desired tile to center on.
 * @param instant Jump to the location instead of slowly moving to it.
 * @return Destination of the viewport was changed (to activate other actions when the viewport is already at the desired position).
 */
bool ScrollMainWindowToTile(TileIndex tile, bool instant)
{
	return ScrollMainWindowTo(TileX(tile) * TILE_SIZE + TILE_SIZE / 2, TileY(tile) * TILE_SIZE + TILE_SIZE / 2, -1, instant);
}

/**
 * Set a tile to display a red error square.
 * @param tile Tile that should show the red error square.
 */
void SetRedErrorSquare(TileIndex tile)
{
	TileIndex old;

	old = _thd.redsq;
	_thd.redsq = tile;

	if (tile != old) {
		if (tile != INVALID_TILE) MarkTileDirtyByTile(tile);
		if (old  != INVALID_TILE) MarkTileDirtyByTile(old);
	}
}

/**
 * Highlight \a w by \a h tiles at the cursor.
 * @param w Width of the highlighted tiles rectangle.
 * @param h Height of the highlighted tiles rectangle.
 */
void SetTileSelectSize(int w, int h)
{
	_thd.new_size.x = w * TILE_SIZE;
	_thd.new_size.y = h * TILE_SIZE;
	_thd.new_outersize.x = 0;
	_thd.new_outersize.y = 0;
}

void SetTileSelectBigSize(int ox, int oy, int sx, int sy)
{
	_thd.offs.x = ox * TILE_SIZE;
	_thd.offs.y = oy * TILE_SIZE;
	_thd.new_outersize.x = sx * TILE_SIZE;
	_thd.new_outersize.y = sy * TILE_SIZE;
}

/**
 * Determine the best autorail highlight type from map coordinates.
 * @param x The map X-coordinate.
 * @param y The map Y-coordinate.
 * @return The best highlight style.
 */
static HighLightStyle GetAutorailHT(int x, int y)
{
	return HT_RAIL | _autorail_piece[x & TILE_UNIT_MASK][y & TILE_UNIT_MASK];
}

/**
 * Reset tile highlighting.
 */
void TileHighlightData::Reset()
{
	this->pos.x = 0;
	this->pos.y = 0;
	this->new_pos.x = 0;
	this->new_pos.y = 0;
}

/**
 * Is the user dragging a 'diagonal rectangle'?
 * @return User is dragging a rotated rectangle.
 */
bool TileHighlightData::IsDraggingDiagonal()
{
	return (this->place_mode & HT_DIAGONAL) != 0 && IsCtrlPressed() && IsLeftButtonDown();
}

/**
 * Get the window that started the current highlighting.
 * @return The window that requested the current tile highlighting, or \c nullptr if not available.
 */
Window *TileHighlightData::GetCallbackWnd()
{
	return FindWindowById(this->window_class, this->window_number);
}



/**
 * Updates tile highlighting for all cases.
 * Uses _thd.selstart and _thd.selend and _thd.place_mode (set elsewhere) to determine _thd.pos and _thd.size
 * Also drawstyle is determined. Uses _thd.new.* as a buffer and calls SetSelectionTilesDirty() twice,
 * Once for the old and once for the new selection.
 * _thd is TileHighlightData, found in viewport.h
 */
void UpdateTileSelection()
{
	int x1;
	int y1;

	if (_thd.freeze) return;

	HighLightStyle new_drawstyle = HT_NONE;
	bool new_diagonal = false;

	if ((_thd.place_mode & HT_DRAG_MASK) == HT_SPECIAL) {
		x1 = _thd.selend.x;
		y1 = _thd.selend.y;
		if (x1 != -1) {
			int x2 = _thd.selstart.x & ~TILE_UNIT_MASK;
			int y2 = _thd.selstart.y & ~TILE_UNIT_MASK;
			x1 &= ~TILE_UNIT_MASK;
			y1 &= ~TILE_UNIT_MASK;

			if (_thd.IsDraggingDiagonal()) {
				new_diagonal = true;
			} else {
				if (x1 >= x2) std::swap(x1, x2);
				if (y1 >= y2) std::swap(y1, y2);
			}
			_thd.new_pos.x = x1;
			_thd.new_pos.y = y1;
			_thd.new_size.x = x2 - x1;
			_thd.new_size.y = y2 - y1;
			if (!new_diagonal) {
				_thd.new_size.x += TILE_SIZE;
				_thd.new_size.y += TILE_SIZE;
			}
			new_drawstyle = _thd.next_drawstyle;
		}
	} else if ((_thd.place_mode & HT_DRAG_MASK) != HT_NONE) {
		Point pt = GetTileBelowCursor();
		x1 = pt.x;
		y1 = pt.y;
		if (x1 != -1) {
			switch (_thd.place_mode & HT_DRAG_MASK) {
				case HT_RECT:
					new_drawstyle = HT_RECT;
					break;
				case HT_POINT:
					new_drawstyle = HT_POINT;
					x1 += TILE_SIZE / 2;
					y1 += TILE_SIZE / 2;
					break;
				case HT_RAIL:
					/* Draw one highlighted tile in any direction */
					new_drawstyle = GetAutorailHT(pt.x, pt.y);
					break;
				case HT_LINE:
					switch (_thd.place_mode & HT_DIR_MASK) {
						case HT_DIR_X: new_drawstyle = HT_LINE | HT_DIR_X; break;
						case HT_DIR_Y: new_drawstyle = HT_LINE | HT_DIR_Y; break;

						case HT_DIR_HU:
						case HT_DIR_HL:
							new_drawstyle = (pt.x & TILE_UNIT_MASK) + (pt.y & TILE_UNIT_MASK) <= TILE_SIZE ? HT_LINE | HT_DIR_HU : HT_LINE | HT_DIR_HL;
							break;

						case HT_DIR_VL:
						case HT_DIR_VR:
							new_drawstyle = (pt.x & TILE_UNIT_MASK) > (pt.y & TILE_UNIT_MASK) ? HT_LINE | HT_DIR_VL : HT_LINE | HT_DIR_VR;
							break;

						default: NOT_REACHED();
					}
					_thd.selstart.x = x1 & ~TILE_UNIT_MASK;
					_thd.selstart.y = y1 & ~TILE_UNIT_MASK;
					break;
				default:
					NOT_REACHED();
			}
			_thd.new_pos.x = x1 & ~TILE_UNIT_MASK;
			_thd.new_pos.y = y1 & ~TILE_UNIT_MASK;
		}
	}

	/* redraw selection */
	if (_thd.drawstyle != new_drawstyle ||
			_thd.pos.x != _thd.new_pos.x || _thd.pos.y != _thd.new_pos.y ||
			_thd.size.x != _thd.new_size.x || _thd.size.y != _thd.new_size.y ||
			_thd.outersize.x != _thd.new_outersize.x ||
			_thd.outersize.y != _thd.new_outersize.y ||
			_thd.diagonal    != new_diagonal) {
		/* Clear the old tile selection? */
		if ((_thd.drawstyle & HT_DRAG_MASK) != HT_NONE) SetSelectionTilesDirty();

		_thd.drawstyle = new_drawstyle;
		_thd.pos = _thd.new_pos;
		_thd.size = _thd.new_size;
		_thd.outersize = _thd.new_outersize;
		_thd.diagonal = new_diagonal;
		_thd.dirty = 0xff;

		/* Draw the new tile selection? */
		if ((new_drawstyle & HT_DRAG_MASK) != HT_NONE) SetSelectionTilesDirty();
	}
}

/**
 * Displays the measurement tooltips when selecting multiple tiles
 * @param text String to be displayed
 */
static inline void ShowMeasurementTooltips(EncodedString &&text)
{
	if (!_settings_client.gui.measure_tooltip) return;
	GuiShowTooltips(_thd.GetCallbackWnd(), std::move(text), TooltipCloseCondition::ExitViewport);
}

static void HideMeasurementTooltips()
{
	CloseWindowById(WindowClass::ToolTips, 0);
}

/**
 * Prepare state for highlighting tiles while dragging with the mouse.
 * @param tile The start tile.
 * @param method The method/limits for what area can be selected.
 * @param process Unique identifier of the thing to do after the dragging is done.
 */
void VpStartPlaceSizing(TileIndex tile, ViewportPlaceMethod method, ViewportDragDropSelectionProcess process)
{
	_thd.select_method = method;
	_thd.select_proc   = process;
	_thd.selend.x = TileX(tile) * TILE_SIZE;
	_thd.selstart.x = TileX(tile) * TILE_SIZE;
	_thd.selend.y = TileY(tile) * TILE_SIZE;
	_thd.selstart.y = TileY(tile) * TILE_SIZE;

	/* Needed so several things (road, autoroad, bridges, ...) are placed correctly.
	 * In effect, placement starts from the centre of a tile
	 */
	if (method == VPM_X_OR_Y || method == VPM_FIX_X || method == VPM_FIX_Y) {
		_thd.selend.x += TILE_SIZE / 2;
		_thd.selend.y += TILE_SIZE / 2;
		_thd.selstart.x += TILE_SIZE / 2;
		_thd.selstart.y += TILE_SIZE / 2;
	}

	HighLightStyle others = _thd.place_mode & ~(HT_DRAG_MASK | HT_DIR_MASK);
	if ((_thd.place_mode & HT_DRAG_MASK) == HT_RECT) {
		_thd.place_mode = HT_SPECIAL | others;
		_thd.next_drawstyle = HT_RECT | others;
	} else if (_thd.place_mode & (HT_RAIL | HT_LINE)) {
		_thd.place_mode = HT_SPECIAL | others;
		_thd.next_drawstyle = _thd.drawstyle | others;
	} else {
		_thd.place_mode = HT_SPECIAL | others;
		_thd.next_drawstyle = HT_POINT | others;
	}
	_special_mouse_mode = SpecialMouseMode::Sizing;
}

/**
 * Drag over the map while holding the left mouse down.
 * @param process The chosen selection process.
 */
void VpStartDragging(ViewportDragDropSelectionProcess process)
{
	_thd.select_method = VPM_X_AND_Y;
	_thd.select_proc = process;
	_thd.selstart.x = 0;
	_thd.selstart.y = 0;
	_thd.next_drawstyle = HT_RECT;

	_special_mouse_mode = SpecialMouseMode::Dragging;
}

void VpSetPlaceSizingLimit(int limit)
{
	_thd.sizelimit = limit;
}

/**
 * Highlights all tiles between a set of two tiles. Used in dock and tunnel placement
 * @param from TileIndex of the first tile to highlight
 * @param to TileIndex of the last tile to highlight
 */
void VpSetPresizeRange(TileIndex from, TileIndex to)
{
	uint64_t distance = DistanceManhattan(from, to) + 1;

	_thd.selend.x = TileX(to) * TILE_SIZE;
	_thd.selend.y = TileY(to) * TILE_SIZE;
	_thd.selstart.x = TileX(from) * TILE_SIZE;
	_thd.selstart.y = TileY(from) * TILE_SIZE;
	_thd.next_drawstyle = HT_RECT;

	/* show measurement only if there is any length to speak of */
	if (distance > 1) {
		ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_LENGTH, distance));
	} else {
		HideMeasurementTooltips();
	}
}

static void VpStartPreSizing()
{
	_thd.selend.x = -1;
	_special_mouse_mode = SpecialMouseMode::Presize;
}

/**
 * What would be the highlight style when trying to build a 2 tile long piece of rail.
 * @param direction The rough direction the drag has been made in.
 * @return The highlight style of the first tile.
 * @note Depending on where on the start tile the click was, and some hysterasis, the
 *       direction for dragging to the east could be either DiagDirection::NE or DiagDirection::SE.
 */
static HighLightStyle Check2x1AutoRail(DiagDirection direction)
{
	int fxpy = _tile_fract_coords.x + _tile_fract_coords.y;
	int sxpy = (_thd.selend.x & TILE_UNIT_MASK) + (_thd.selend.y & TILE_UNIT_MASK);
	int fxmy = _tile_fract_coords.x - _tile_fract_coords.y;
	int sxmy = (_thd.selend.x & TILE_UNIT_MASK) - (_thd.selend.y & TILE_UNIT_MASK);

	switch (direction) {
		default: NOT_REACHED();
		case DiagDirection::SE: // end piece is lower right
			if (fxpy >= 20 && sxpy <= 12) return HT_DIR_HL;
			if (fxmy < -3 && sxmy > 3) return HT_DIR_VR;
			return HT_DIR_Y;

		case DiagDirection::NW:
			if (fxmy > 3 && sxmy < -3) return HT_DIR_VL;
			if (fxpy <= 12 && sxpy >= 20) return HT_DIR_HU;
			return HT_DIR_Y;

		case DiagDirection::SW:
			if (fxmy > 3 && sxmy < -3) return HT_DIR_VL;
			if (fxpy >= 20 && sxpy <= 12) return HT_DIR_HL;
			return HT_DIR_X;

		case DiagDirection::NE:
			if (fxmy < -3 && sxmy > 3) return HT_DIR_VR;
			if (fxpy <= 12 && sxpy >= 20) return HT_DIR_HU;
			return HT_DIR_X;
	}
}

/**
 * Check if the direction of start and end tile should be swapped based on
 * the dragging-style. Default directions are:
 * in the case of a line (HT_RAIL, HT_LINE):  Direction::NE, Direction::NW, Direction::N, Direction::E
 * in the case of a rect (HT_RECT, HT_POINT): Direction::S, Direction::E
 * For example dragging a rectangle area from south to north should be swapped to
 * north-south (Direction::S) to obtain the same results with less code. This is what
 * the return value signifies.
 * @param style HighLightStyle dragging style
 * @param start_tile start tile of drag
 * @param end_tile end tile of drag
 * @return boolean value which when true means start/end should be swapped
 */
static bool SwapDirection(HighLightStyle style, TileIndex start_tile, TileIndex end_tile)
{
	uint start_x = TileX(start_tile);
	uint start_y = TileY(start_tile);
	uint end_x = TileX(end_tile);
	uint end_y = TileY(end_tile);

	switch (style & HT_DRAG_MASK) {
		case HT_RAIL:
		case HT_LINE: return (end_x > start_x || (end_x == start_x && end_y > start_y));

		case HT_RECT:
		case HT_POINT: return (end_x != start_x && end_y < start_y);
		default: NOT_REACHED();
	}

	return false;
}

/**
 * Calculates height difference between one tile and another.
 * Multiplies the result to suit the standard given by #TILE_HEIGHT_STEP.
 *
 * To correctly get the height difference we need the direction we are dragging
 * in, as well as with what kind of tool we are dragging. For example a horizontal
 * autorail tool that starts in bottom and ends at the top of a tile will need the
 * maximum of SW, S and SE, N corners respectively. This is handled by the lookup table below
 * See #_tileoffs_by_dir in map.cpp for the direction enums if you can't figure out the values yourself.
 * @param style      Highlighting style of the drag. This includes direction and style (autorail, rect, etc.)
 * @param distance   Number of tiles dragged, important for horizontal/vertical drags, ignored for others.
 * @param start_tile Start tile of the drag operation.
 * @param end_tile   End tile of the drag operation.
 * @return Height difference between two tiles. The tile measurement tool utilizes this value in its tooltip.
 */
static int CalcHeightdiff(HighLightStyle style, uint distance, TileIndex start_tile, TileIndex end_tile)
{
	bool swap = SwapDirection(style, start_tile, end_tile);
	uint h0, h1; // Start height and end height.

	if (start_tile == end_tile) return 0;
	if (swap) std::swap(start_tile, end_tile);

	switch (style & HT_DRAG_MASK) {
		case HT_RECT:
			/* In the case of an area we can determine whether we were dragging south or
			 * east by checking the X-coordinates of the tiles */
			if (TileX(end_tile) > TileX(start_tile)) {
				/* Dragging south does not need to change the start tile. */
				end_tile = TileAddByDir(end_tile, Direction::S);
			} else {
				/* Dragging east. */
				start_tile = TileAddByDir(start_tile, Direction::SW);
				end_tile = TileAddByDir(end_tile, Direction::SE);
			}
			[[fallthrough]];

		case HT_POINT:
			h0 = TileHeight(start_tile);
			h1 = TileHeight(end_tile);
			break;
		default: { // All other types, this is mostly only line/autorail
			static const HighLightStyle flip_style_direction[] = {
				HT_DIR_X, HT_DIR_Y, HT_DIR_HL, HT_DIR_HU, HT_DIR_VR, HT_DIR_VL
			};
			static const std::pair<TileIndexDiffC, TileIndexDiffC> start_heightdiff_line_by_dir[] = {
				{ {1, 0}, {1, 1} }, // HT_DIR_X
				{ {0, 1}, {1, 1} }, // HT_DIR_Y
				{ {1, 0}, {0, 0} }, // HT_DIR_HU
				{ {1, 0}, {1, 1} }, // HT_DIR_HL
				{ {1, 0}, {1, 1} }, // HT_DIR_VL
				{ {0, 1}, {1, 1} }, // HT_DIR_VR
			};
			static const std::pair<TileIndexDiffC, TileIndexDiffC> end_heightdiff_line_by_dir[] = {
				{ {0, 1}, {0, 0} }, // HT_DIR_X
				{ {1, 0}, {0, 0} }, // HT_DIR_Y
				{ {0, 1}, {0, 0} }, // HT_DIR_HU
				{ {1, 1}, {0, 1} }, // HT_DIR_HL
				{ {1, 0}, {0, 0} }, // HT_DIR_VL
				{ {0, 0}, {0, 1} }, // HT_DIR_VR
			};
			static_assert(std::size(start_heightdiff_line_by_dir) == HT_DIR_END);
			static_assert(std::size(end_heightdiff_line_by_dir) == HT_DIR_END);

			distance %= 2; // we're only interested if the distance is even or uneven
			style &= HT_DIR_MASK;
			assert(style < HT_DIR_END);

			/* To handle autorail, we do some magic to be able to use a lookup table.
			 * Firstly if we drag the other way around, we switch start&end, and if needed
			 * also flip the drag-position. Eg if it was on the left, and the distance is even
			 * that means the end, which is now the start is on the right */
			if (swap && distance == 0) style = flip_style_direction[style];

			/* Lambda to help calculating the height at one side of the line. */
			auto get_height = [](auto &tile, auto &heightdiffs) {
				return std::max(
					TileHeight(TileAdd(tile, ToTileIndexDiff(heightdiffs.first))),
					TileHeight(TileAdd(tile, ToTileIndexDiff(heightdiffs.second))));
			};

			/* Use lookup table for start-tile based on HighLightStyle direction */
			h0 = get_height(start_tile, start_heightdiff_line_by_dir[style]);

			/* Use lookup table for end-tile based on HighLightStyle direction
			 * flip around side (lower/upper, left/right) based on distance */
			if (distance == 0) style = flip_style_direction[style];
			h1 = get_height(end_tile, end_heightdiff_line_by_dir[style]);
			break;
		}
	}

	if (swap) std::swap(h0, h1);
	return (int)(h1 - h0) * TILE_HEIGHT_STEP;
}

/**
 * Check for underflowing the map.
 * @param test  the variable to test for underflowing
 * @param other the other variable to update to keep the line
 * @param mult  the constant to multiply the difference by for \c other
 */
static void CheckUnderflow(int &test, int &other, int mult)
{
	if (test >= 0) return;

	other += mult * test;
	test = 0;
}

/**
 * Check for overflowing the map.
 * @param test  the variable to test for overflowing
 * @param other the other variable to update to keep the line
 * @param max   the maximum value for the \c test variable
 * @param mult  the constant to multiply the difference by for \c other
 */
static void CheckOverflow(int &test, int &other, int max, int mult)
{
	if (test <= max) return;

	other += mult * (test - max);
	test = max;
}

/**
 * Determine and set the draw style, as well as the end point of the drag.
 * @param x The current X-coordinate of the mouse in map coordinates.
 * @param y The current Y-coordinate of the mouse in map coordinates.
 * @param method The user chosen method for dragging rails (specific orientation, autorail).
 */
static void CalcRaildirsDrawstyle(int x, int y, int method)
{
	HighLightStyle b;

	int dx = _thd.selstart.x - (_thd.selend.x & ~TILE_UNIT_MASK);
	int dy = _thd.selstart.y - (_thd.selend.y & ~TILE_UNIT_MASK);
	uint w = abs(dx) + TILE_SIZE;
	uint h = abs(dy) + TILE_SIZE;

	if (method & ~(VPM_RAILDIRS | VPM_SIGNALDIRS)) {
		/* We 'force' a selection direction; first four rail buttons. */
		method &= ~(VPM_RAILDIRS | VPM_SIGNALDIRS);
		int raw_dx = _thd.selstart.x - _thd.selend.x;
		int raw_dy = _thd.selstart.y - _thd.selend.y;
		switch (method) {
			case VPM_FIX_X:
				b = HT_LINE | HT_DIR_Y;
				x = _thd.selstart.x;
				break;

			case VPM_FIX_Y:
				b = HT_LINE | HT_DIR_X;
				y = _thd.selstart.y;
				break;

			case VPM_FIX_HORIZONTAL:
				if (dx == -dy) {
					/* We are on a straight horizontal line. Determine the 'rail'
					 * to build based the sub tile location. */
					b = (x & TILE_UNIT_MASK) + (y & TILE_UNIT_MASK) >= TILE_SIZE ? HT_LINE | HT_DIR_HL : HT_LINE | HT_DIR_HU;
				} else {
					/* We are not on a straight line. Determine the rail to build
					 * based on whether we are above or below it. */
					b = dx + dy >= (int)TILE_SIZE ? HT_LINE | HT_DIR_HU : HT_LINE | HT_DIR_HL;

					/* Calculate where a horizontal line through the start point and
					 * a vertical line from the selected end point intersect and
					 * use that point as the end point. */
					int offset = (raw_dx - raw_dy) / 2;
					x = _thd.selstart.x - (offset & ~TILE_UNIT_MASK);
					y = _thd.selstart.y + (offset & ~TILE_UNIT_MASK);

					/* 'Build' the last half rail tile if needed */
					if ((offset & TILE_UNIT_MASK) > (TILE_SIZE / 2)) {
						if (dx + dy >= (int)TILE_SIZE) {
							x -= (int)TILE_SIZE;
						} else {
							y += (int)TILE_SIZE;
						}
					}

					/* Make sure we do not overflow the map! */
					CheckUnderflow(x, y, 1);
					CheckUnderflow(y, x, 1);
					CheckOverflow(x, y, (Map::MaxX() - 1) * TILE_SIZE, 1);
					CheckOverflow(y, x, (Map::MaxY() - 1) * TILE_SIZE, 1);
					assert(x >= 0 && y >= 0 && x <= (int)(Map::MaxX() * TILE_SIZE) && y <= (int)(Map::MaxY() * TILE_SIZE));
				}
				break;

			case VPM_FIX_VERTICAL:
				if (dx == dy) {
					/* We are on a straight vertical line. Determine the 'rail'
					 * to build based the sub tile location. */
					b = (x & TILE_UNIT_MASK) > (y & TILE_UNIT_MASK) ? HT_LINE | HT_DIR_VL : HT_LINE | HT_DIR_VR;
				} else {
					/* We are not on a straight line. Determine the rail to build
					 * based on whether we are left or right from it. */
					b = dx < dy ? HT_LINE | HT_DIR_VL : HT_LINE | HT_DIR_VR;

					/* Calculate where a vertical line through the start point and
					 * a horizontal line from the selected end point intersect and
					 * use that point as the end point. */
					int offset = (raw_dx + raw_dy + (int)TILE_SIZE) / 2;
					x = _thd.selstart.x - (offset & ~TILE_UNIT_MASK);
					y = _thd.selstart.y - (offset & ~TILE_UNIT_MASK);

					/* 'Build' the last half rail tile if needed */
					if ((offset & TILE_UNIT_MASK) > (TILE_SIZE / 2)) {
						if (dx < dy) {
							y -= (int)TILE_SIZE;
						} else {
							x -= (int)TILE_SIZE;
						}
					}

					/* Make sure we do not overflow the map! */
					CheckUnderflow(x, y, -1);
					CheckUnderflow(y, x, -1);
					CheckOverflow(x, y, (Map::MaxX() - 1) * TILE_SIZE, -1);
					CheckOverflow(y, x, (Map::MaxY() - 1) * TILE_SIZE, -1);
					assert(x >= 0 && y >= 0 && x <= (int)(Map::MaxX() * TILE_SIZE) && y <= (int)(Map::MaxY() * TILE_SIZE));
				}
				break;

			default:
				NOT_REACHED();
		}
	} else if (TileVirtXY(_thd.selstart.x, _thd.selstart.y) == TileVirtXY(x, y)) { // check if we're only within one tile
		if (method & VPM_RAILDIRS) {
			b = GetAutorailHT(x, y);
		} else { // rect for autosignals on one tile
			b = HT_RECT;
		}
	} else if (h == TILE_SIZE) { // Is this in X direction?
		if (dx == (int)TILE_SIZE) { // 2x1 special handling
			b = Check2x1AutoRail(DiagDirection::NE) | HT_LINE;
		} else if (dx == -(int)TILE_SIZE) {
			b = Check2x1AutoRail(DiagDirection::SW) | HT_LINE;
		} else {
			b = HT_LINE | HT_DIR_X;
		}
		y = _thd.selstart.y;
	} else if (w == TILE_SIZE) { // Or Y direction?
		if (dy == (int)TILE_SIZE) { // 2x1 special handling
			b = Check2x1AutoRail(DiagDirection::NW) | HT_LINE;
		} else if (dy == -(int)TILE_SIZE) { // 2x1 other direction
			b = Check2x1AutoRail(DiagDirection::SE) | HT_LINE;
		} else {
			b = HT_LINE | HT_DIR_Y;
		}
		x = _thd.selstart.x;
	} else if (w > h * 2) { // still count as x dir?
		b = HT_LINE | HT_DIR_X;
		y = _thd.selstart.y;
	} else if (h > w * 2) { // still count as y dir?
		b = HT_LINE | HT_DIR_Y;
		x = _thd.selstart.x;
	} else { // complicated direction
		int d = w - h;
		_thd.selend.x = _thd.selend.x & ~TILE_UNIT_MASK;
		_thd.selend.y = _thd.selend.y & ~TILE_UNIT_MASK;

		/* four cases. */
		if (x > _thd.selstart.x) {
			if (y > _thd.selstart.y) {
				/* south */
				if (d == 0) {
					b = (x & TILE_UNIT_MASK) > (y & TILE_UNIT_MASK) ? HT_LINE | HT_DIR_VL : HT_LINE | HT_DIR_VR;
				} else if (d >= 0) {
					x = _thd.selstart.x + h;
					b = HT_LINE | HT_DIR_VL;
				} else {
					y = _thd.selstart.y + w;
					b = HT_LINE | HT_DIR_VR;
				}
			} else {
				/* west */
				if (d == 0) {
					b = (x & TILE_UNIT_MASK) + (y & TILE_UNIT_MASK) >= TILE_SIZE ? HT_LINE | HT_DIR_HL : HT_LINE | HT_DIR_HU;
				} else if (d >= 0) {
					x = _thd.selstart.x + h;
					b = HT_LINE | HT_DIR_HL;
				} else {
					y = _thd.selstart.y - w;
					b = HT_LINE | HT_DIR_HU;
				}
			}
		} else {
			if (y > _thd.selstart.y) {
				/* east */
				if (d == 0) {
					b = (x & TILE_UNIT_MASK) + (y & TILE_UNIT_MASK) >= TILE_SIZE ? HT_LINE | HT_DIR_HL : HT_LINE | HT_DIR_HU;
				} else if (d >= 0) {
					x = _thd.selstart.x - h;
					b = HT_LINE | HT_DIR_HU;
				} else {
					y = _thd.selstart.y + w;
					b = HT_LINE | HT_DIR_HL;
				}
			} else {
				/* north */
				if (d == 0) {
					b = (x & TILE_UNIT_MASK) > (y & TILE_UNIT_MASK) ? HT_LINE | HT_DIR_VL : HT_LINE | HT_DIR_VR;
				} else if (d >= 0) {
					x = _thd.selstart.x - h;
					b = HT_LINE | HT_DIR_VR;
				} else {
					y = _thd.selstart.y - w;
					b = HT_LINE | HT_DIR_VL;
				}
			}
		}
	}

	if (_settings_client.gui.measure_tooltip) {
		TileIndex t0 = TileVirtXY(_thd.selstart.x, _thd.selstart.y);
		TileIndex t1 = TileVirtXY(x, y);
		uint distance = DistanceManhattan(t0, t1) + 1;

		if (distance == 1) {
			HideMeasurementTooltips();
		} else {
			int heightdiff = CalcHeightdiff(b, distance, t0, t1);
			/* If we are showing a tooltip for horizontal or vertical drags,
			 * 2 tiles have a length of 1. To bias towards the ceiling we add
			 * one before division. It feels more natural to count 3 lengths as 2 */
			if ((b & HT_DIR_MASK) != HT_DIR_X && (b & HT_DIR_MASK) != HT_DIR_Y) {
				distance = CeilDiv(distance, 2);
			}

			if (heightdiff == 0) {
				ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_LENGTH, distance));
			} else {
				ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_LENGTH_HEIGHTDIFF, distance, heightdiff));
			}
		}
	}

	_thd.selend.x = x;
	_thd.selend.y = y;
	_thd.next_drawstyle = b;
}

/**
 * Selects tiles while dragging
 * @param x X coordinate of end of selection
 * @param y Y coordinate of end of selection
 * @param method modifies the way tiles are selected. Possible
 * methods are VPM_* in viewport.h
 */
void VpSelectTilesWithMethod(int x, int y, ViewportPlaceMethod method)
{
	int sx, sy;
	HighLightStyle style;

	if (x == -1) {
		_thd.selend.x = -1;
		return;
	}

	/* Special handling of drag in any (8-way) direction */
	if (method & (VPM_RAILDIRS | VPM_SIGNALDIRS)) {
		_thd.selend.x = x;
		_thd.selend.y = y;
		CalcRaildirsDrawstyle(x, y, method);
		return;
	}

	/* Needed so level-land is placed correctly */
	if ((_thd.next_drawstyle & HT_DRAG_MASK) == HT_POINT) {
		x += TILE_SIZE / 2;
		y += TILE_SIZE / 2;
	}

	sx = _thd.selstart.x;
	sy = _thd.selstart.y;

	int limit = 0;

	switch (method) {
		case VPM_X_OR_Y: // drag in X or Y direction
			if (abs(sy - y) < abs(sx - x)) {
				y = sy;
				style = HT_DIR_X;
			} else {
				x = sx;
				style = HT_DIR_Y;
			}
			goto calc_heightdiff_single_direction;

		case VPM_X_LIMITED: // Drag in X direction (limited size).
			limit = (_thd.sizelimit - 1) * TILE_SIZE;
			[[fallthrough]];

		case VPM_FIX_X: // drag in Y direction
			x = sx;
			style = HT_DIR_Y;
			goto calc_heightdiff_single_direction;

		case VPM_Y_LIMITED: // Drag in Y direction (limited size).
			limit = (_thd.sizelimit - 1) * TILE_SIZE;
			[[fallthrough]];

		case VPM_FIX_Y: // drag in X direction
			y = sy;
			style = HT_DIR_X;

calc_heightdiff_single_direction:;
			if (limit > 0) {
				x = sx + Clamp(x - sx, -limit, limit);
				y = sy + Clamp(y - sy, -limit, limit);
			}
			if (_settings_client.gui.measure_tooltip) {
				TileIndex t0 = TileVirtXY(sx, sy);
				TileIndex t1 = TileVirtXY(x, y);
				uint distance = DistanceManhattan(t0, t1) + 1;

				if (distance == 1) {
					HideMeasurementTooltips();
				} else {
					/* With current code passing a HT_LINE style to calculate the height
					 * difference is enough. However if/when a point-tool is created
					 * with this method, function should be called with new_style (below)
					 * instead of HT_LINE | style case HT_POINT is handled specially
					 * new_style := (_thd.next_drawstyle & HT_RECT) ? HT_LINE | style : _thd.next_drawstyle; */
					int heightdiff = CalcHeightdiff(HT_LINE | style, 0, t0, t1);

					if (heightdiff == 0) {
						ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_LENGTH, distance));
					} else {
						ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_LENGTH_HEIGHTDIFF, distance, heightdiff));
					}
				}
			}
			break;

		case VPM_X_AND_Y_LIMITED: // Drag an X by Y constrained rect area.
			limit = (_thd.sizelimit - 1) * TILE_SIZE;
			x = sx + Clamp(x - sx, -limit, limit);
			y = sy + Clamp(y - sy, -limit, limit);
			[[fallthrough]];

		case VPM_X_AND_Y: // drag an X by Y area
			if (_settings_client.gui.measure_tooltip) {
				TileIndex t0 = TileVirtXY(sx, sy);
				TileIndex t1 = TileVirtXY(x, y);
				uint dx = Delta(TileX(t0), TileX(t1)) + 1;
				uint dy = Delta(TileY(t0), TileY(t1)) + 1;

				/* If dragging an area (eg dynamite tool) and it is actually a single
				 * row/column, change the type to 'line' to get proper calculation for height */
				style = (HighLightStyle)_thd.next_drawstyle;
				if (_thd.IsDraggingDiagonal()) {
					/* Determine the "area" of the diagonal dragged selection.
					 * We assume the area is the number of tiles along the X
					 * edge and the number of tiles along the Y edge. However,
					 * multiplying these two numbers does not give the exact
					 * number of tiles; basically we are counting the black
					 * squares on a chess board and ignore the white ones to
					 * make the tile counts at the edges match up. There is no
					 * other way to make a proper count though.
					 *
					 * First convert to the rotated coordinate system. */
					int dist_x = TileX(t0) - TileX(t1);
					int dist_y = TileY(t0) - TileY(t1);
					int a_max = dist_x + dist_y;
					int b_max = dist_y - dist_x;

					/* Now determine the size along the edge, but due to the
					 * chess board principle this counts double. */
					a_max = abs(a_max + (a_max > 0 ? 2 : -2)) / 2;
					b_max = abs(b_max + (b_max > 0 ? 2 : -2)) / 2;

					/* We get a 1x1 on normal 2x1 rectangles, due to it being
					 * a seen as two sides. As the result for actual building
					 * will be the same as non-diagonal dragging revert to that
					 * behaviour to give it a more normally looking size. */
					if (a_max != 1 || b_max != 1) {
						dx = a_max;
						dy = b_max;
					}
				} else if (style & HT_RECT) {
					if (dx == 1) {
						style = HT_LINE | HT_DIR_Y;
					} else if (dy == 1) {
						style = HT_LINE | HT_DIR_X;
					}
				}

				if (dx != 1 || dy != 1) {
					int heightdiff = CalcHeightdiff(style, 0, t0, t1);

					dx -= (style & HT_POINT ? 1 : 0);
					dy -= (style & HT_POINT ? 1 : 0);

					if (heightdiff == 0) {
						ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_AREA, dx, dy));
					} else {
						ShowMeasurementTooltips(GetEncodedString(STR_MEASURE_AREA_HEIGHTDIFF, dx, dy, heightdiff));
					}
				}
			}
			break;

		default: NOT_REACHED();
	}

	_thd.selend.x = x;
	_thd.selend.y = y;
}

/**
 * Handle the mouse while dragging for placement/resizing.
 * @return State of handling the event.
 */
EventState VpHandlePlaceSizingDrag()
{
	if (_special_mouse_mode != SpecialMouseMode::Sizing && _special_mouse_mode != SpecialMouseMode::Dragging) return EventState::NotHandled;

	/* stop drag mode if the window has been closed */
	Window *w = _thd.GetCallbackWnd();
	if (w == nullptr) {
		ResetObjectToPlace();
		return EventState::Handled;
	}

	/* while dragging execute the drag procedure of the corresponding window (mostly VpSelectTilesWithMethod() ) */
	if (IsLeftButtonDown()) {
		if (_special_mouse_mode == SpecialMouseMode::Dragging) {
			/* Only register a drag event when the mouse moved. */
			if (_thd.new_pos.x == _thd.selstart.x && _thd.new_pos.y == _thd.selstart.y) return EventState::Handled;
			_thd.selstart.x = _thd.new_pos.x;
			_thd.selstart.y = _thd.new_pos.y;
		}

		w->OnPlaceDrag(_thd.select_method, _thd.select_proc, GetTileBelowCursor());
		return EventState::Handled;
	}

	/* Mouse button released. */
	_special_mouse_mode = SpecialMouseMode::None;
	if (_special_mouse_mode == SpecialMouseMode::Dragging) return EventState::Handled;

	/* Keep the selected tool, but reset it to the original mode. */
	HighLightStyle others = _thd.place_mode & ~(HT_DRAG_MASK | HT_DIR_MASK);
	if ((_thd.next_drawstyle & HT_DRAG_MASK) == HT_RECT) {
		_thd.place_mode = HT_RECT | others;
	} else if (_thd.select_method & VPM_SIGNALDIRS) {
		_thd.place_mode = HT_RECT | others;
	} else if (_thd.select_method & VPM_RAILDIRS) {
		_thd.place_mode = (_thd.select_method & ~VPM_RAILDIRS) ? _thd.next_drawstyle : (HT_RAIL | others);
	} else {
		_thd.place_mode = HT_POINT | others;
	}
	SetTileSelectSize(1, 1);

	HideMeasurementTooltips();
	w->OnPlaceMouseUp(_thd.select_method, _thd.select_proc, _thd.selend, TileVirtXY(_thd.selstart.x, _thd.selstart.y), TileVirtXY(_thd.selend.x, _thd.selend.y));

	return EventState::Handled;
}

/**
 * Change the cursor and mouse click/drag handling to a mode for performing special operations like tile area selection, object placement, etc.
 * @param icon New shape of the mouse cursor.
 * @param pal Palette to use.
 * @param mode Mode to perform.
 * @param w %Window requesting the mode change.
 */
void SetObjectToPlaceWnd(CursorID icon, PaletteID pal, HighLightStyle mode, Window *w)
{
	SetObjectToPlace(icon, pal, mode, w->window_class, w->window_number);
}

#include "table/animcursors.h"

/**
 * Change the cursor and mouse click/drag handling to a mode for performing special operations like tile area selection, object placement, etc.
 * @param icon New shape of the mouse cursor.
 * @param pal Palette to use.
 * @param mode Mode to perform.
 * @param window_class %Window class of the window requesting the mode change.
 * @param window_num Number of the window in its class requesting the mode change.
 */
void SetObjectToPlace(CursorID icon, PaletteID pal, HighLightStyle mode, WindowClass window_class, WindowNumber window_num)
{
	if (_thd.window_class != WindowClass::Invalid) {
		/* Undo clicking on button and drag & drop */
		Window *w = _thd.GetCallbackWnd();
		/* Call the abort function, but set the window class to something
		 * that will never be used to avoid infinite loops. Setting it to
		 * the 'next' window class must not be done because recursion into
		 * this function might in some cases reset the newly set object to
		 * place or not properly reset the original selection. */
		_thd.window_class = WindowClass::Invalid;
		if (w != nullptr) {
			w->OnPlaceObjectAbort();
			HideMeasurementTooltips();
		}
	}

	/* Mark the old selection dirty, in case the selection shape or colour changes */
	if ((_thd.drawstyle & HT_DRAG_MASK) != HT_NONE) SetSelectionTilesDirty();

	SetTileSelectSize(1, 1);

	_thd.make_square_red = false;

	if (mode == HT_DRAG) { // HT_DRAG is for dragdropping trains in the depot window
		mode = HT_NONE;
		_special_mouse_mode = SpecialMouseMode::DragDrop;
	} else {
		_special_mouse_mode = SpecialMouseMode::None;
	}

	_thd.place_mode = mode;
	_thd.window_class = window_class;
	_thd.window_number = window_num;

	if ((mode & HT_DRAG_MASK) == HT_SPECIAL) { // special tools, like tunnels or docks start with presizing mode
		VpStartPreSizing();
	}

	SetCursor(icon, pal);
}

/** Reset the cursor and mouse mode handling back to default (normal cursor, only clicking in windows). */
void ResetObjectToPlace()
{
	SetObjectToPlace(SPR_CURSOR_MOUSE, PAL_NONE, HT_NONE, WindowClass::MainWindow, 0);
}

Point GetViewportStationMiddle(const Viewport &vp, const Station *st)
{
	int x = TileX(st->xy) * TILE_SIZE;
	int y = TileY(st->xy) * TILE_SIZE;
	int z = GetSlopePixelZ(Clamp(x, 0, Map::SizeX() * TILE_SIZE - 1), Clamp(y, 0, Map::SizeY() * TILE_SIZE - 1));

	Point p = RemapCoords(x, y, z);
	p.x = UnScaleByZoom(p.x - vp.virtual_left, vp.zoom) + vp.left;
	p.y = UnScaleByZoom(p.y - vp.virtual_top, vp.zoom) + vp.top;
	return p;
}

/** Helper class for getting the best sprite sorter. */
struct ViewportSSCSS {
	VpSorterChecker fct_checker; ///< The check function.
	VpSpriteSorter fct_sorter;   ///< The sorting function.
};

/** List of sorters ordered from best to worst. */
static const ViewportSSCSS _vp_sprite_sorters[] = {
#ifdef WITH_SSE
	{ &ViewportSortParentSpritesSSE41Checker, &ViewportSortParentSpritesSSE41 },
#endif
	{ []() { return true; /* Always available */ }, &ViewportSortParentSprites }
};

/** Choose the "best" sprite sorter and set _vp_sprite_sorter. */
void InitializeSpriteSorter()
{
	for (const auto &sprite_sorter : _vp_sprite_sorters) {
		if (sprite_sorter.fct_checker()) {
			_vp_sprite_sorter = sprite_sorter.fct_sorter;
			break;
		}
	}
	assert(_vp_sprite_sorter != nullptr);
}

/**
 * Scroll players main viewport.
 * @param flags type of operation
 * @param tile tile to center viewport on
 * @param target ViewportScrollTarget of scroll target
 * @param ref company or client id depending on the target
 * @return the cost of this operation or an error
 */
CommandCost CmdScrollViewport(DoCommandFlags flags, TileIndex tile, ViewportScrollTarget target, uint32_t ref)
{
	if (_current_company != OWNER_DEITY) return CMD_ERROR;
	switch (target) {
		case ViewportScrollTarget::Everyone:
			break;
		case ViewportScrollTarget::Company:
			if (_local_company != (CompanyID)ref) return CommandCost();
			break;
		case ViewportScrollTarget::Client:
			if (_network_own_client_id != (ClientID)ref) return CommandCost();
			break;
		default:
			return CMD_ERROR;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		ResetObjectToPlace();
		ScrollMainWindowToTile(tile);
	}
	return CommandCost();
}

void MarkCatchmentTilesDirty()
{
	if (_viewport_highlight_town != nullptr) {
		MarkWholeScreenDirty();
		return;
	}

	if (_viewport_highlight_station != nullptr) {
		if (_viewport_highlight_station->catchment_tiles.IsEmpty()) {
			MarkWholeScreenDirty();
			_viewport_highlight_station = nullptr;
		} else {
			for (TileIndex tile : _viewport_highlight_station->catchment_tiles) {
				MarkTileDirtyByTile(tile);
			}
		}
	}

	if (_viewport_highlight_station_rect != nullptr) {
		if (!_viewport_highlight_station_rect->IsInUse()) {
			_viewport_highlight_station_rect = nullptr;
		}
		MarkWholeScreenDirty();
	}

	if (_viewport_highlight_waypoint != nullptr) {
		if (!_viewport_highlight_waypoint->IsInUse()) {
			_viewport_highlight_waypoint = nullptr;
		}
		MarkWholeScreenDirty();
	}

	if (_viewport_highlight_waypoint_rect != nullptr) {
		if (!_viewport_highlight_waypoint_rect->IsInUse()) {
			_viewport_highlight_waypoint_rect = nullptr;
		}
		MarkWholeScreenDirty();
	}
}

static void SetWindowDirtyForViewportCatchment()
{
	if (_viewport_highlight_station != nullptr) SetWindowDirty(WindowClass::StationView, _viewport_highlight_station->index);
	if (_viewport_highlight_station_rect != nullptr) SetWindowDirty(WindowClass::StationView, _viewport_highlight_station_rect->index);
	if (_viewport_highlight_waypoint != nullptr) SetWindowDirty(WindowClass::WaypointView, _viewport_highlight_waypoint->index);
	if (_viewport_highlight_waypoint_rect != nullptr) SetWindowDirty(WindowClass::WaypointView, _viewport_highlight_waypoint_rect->index);
	if (_viewport_highlight_town != nullptr) SetWindowDirty(WindowClass::TownView, _viewport_highlight_town->index);
}

static void ClearViewportCatchment()
{
	MarkCatchmentTilesDirty();
	_viewport_highlight_station = nullptr;
	_viewport_highlight_station_rect = nullptr;
	_viewport_highlight_waypoint = nullptr;
	_viewport_highlight_waypoint_rect = nullptr;
	_viewport_highlight_town = nullptr;
}

/**
 * Select or deselect station for coverage area highlight.
 * Selecting a station will deselect a town.
 * @param *st Station in question
 * @param sel Select or deselect given station
 */
void SetViewportCatchmentStation(const Station *st, bool sel)
{
	SetWindowDirtyForViewportCatchment();
	/* Mark tiles dirty for redrawing and update selected station if a different station is already highlighted. */
	if (sel && _viewport_highlight_station != st) {
		ClearViewportCatchment();
		_viewport_highlight_station = st;
		MarkCatchmentTilesDirty();
	/* Mark tiles dirty for redrawing and clear station selection if deselecting highlight. */
	} else if (!sel && _viewport_highlight_station == st) {
		MarkCatchmentTilesDirty();
		_viewport_highlight_station = nullptr;
	}
	/* Redraw the currently selected station window */
	if (_viewport_highlight_station != nullptr) SetWindowDirty(WindowClass::StationView, _viewport_highlight_station->index);
}

/**
 * Select or deselect station for rectangle area highlight.
 * Selecting a station will deselect a town.
 * @param *st Station in question
 * @param sel Select or deselect given station
 */
void SetViewportStationRect(const Station *st, bool sel)
{
	SetWindowDirtyForViewportCatchment();
	/* Mark tiles dirty for redrawing and update selected station if a different station is already highlighted. */
	if (sel && _viewport_highlight_station_rect != st) {
		ClearViewportCatchment();
		_viewport_highlight_station_rect = st;
		MarkCatchmentTilesDirty();
	/* Mark tiles dirty for redrawing and clear station selection if deselecting highlight. */
	} else if (!sel && _viewport_highlight_station_rect == st) {
		MarkCatchmentTilesDirty();
		_viewport_highlight_station_rect = nullptr;
	}
	/* Redraw the currently selected station window */
	if (_viewport_highlight_station_rect != nullptr) SetWindowDirty(WindowClass::StationView, _viewport_highlight_station_rect->index);
}

/**
 * Select or deselect waypoint for coverage area highlight.
 * Selecting a waypoint will deselect a town.
 * @param *wp Waypoint in question
 * @param sel Select or deselect given waypoint
 */
void SetViewportCatchmentWaypoint(const Waypoint *wp, bool sel)
{
	SetWindowDirtyForViewportCatchment();
	/* Mark tiles dirty for redrawing and update selected waypoint if a different waypoint is already highlighted. */
	if (sel && _viewport_highlight_waypoint != wp) {
		ClearViewportCatchment();
		_viewport_highlight_waypoint = wp;
		MarkCatchmentTilesDirty();
	/* Mark tiles dirty for redrawing and clear waypoint selection if deselecting highlight. */
	} else if (!sel && _viewport_highlight_waypoint == wp) {
		MarkCatchmentTilesDirty();
		_viewport_highlight_waypoint = nullptr;
	}
	/* Redraw the currently selected waypoint window */
	if (_viewport_highlight_waypoint != nullptr) SetWindowDirty(WindowClass::WaypointView, _viewport_highlight_waypoint->index);
}

/**
 * Select or deselect waypoint for rectangle area highlight.
 * Selecting a waypoint will deselect a town.
 * @param *wp Waypoint in question
 * @param sel Select or deselect given waypoint
 */
void SetViewportWaypointRect(const Waypoint *wp, bool sel)
{
	SetWindowDirtyForViewportCatchment();
	/* Mark tiles dirty for redrawing and update selected waypoint if a different waypoint is already highlighted. */
	if (sel && _viewport_highlight_waypoint_rect != wp) {
		ClearViewportCatchment();
		_viewport_highlight_waypoint_rect = wp;
		MarkCatchmentTilesDirty();
	/* Mark tiles dirty for redrawing and clear waypoint selection if deselecting highlight. */
	} else if (!sel && _viewport_highlight_waypoint_rect == wp) {
		MarkCatchmentTilesDirty();
		_viewport_highlight_waypoint_rect = nullptr;
	}
	/* Redraw the currently selected waypoint window */
	if (_viewport_highlight_waypoint_rect != nullptr) SetWindowDirty(WindowClass::WaypointView, _viewport_highlight_waypoint_rect->index);
}

/**
 * Select or deselect town for coverage area highlight.
 * Selecting a town will deselect a station.
 * @param *t Town in question
 * @param sel Select or deselect given town
 */
void SetViewportCatchmentTown(const Town *t, bool sel)
{
	SetWindowDirtyForViewportCatchment();
	/* Mark tiles dirty for redrawing and update selected town if a different town is already highlighted. */
	if (sel && _viewport_highlight_town != t) {
		ClearViewportCatchment();
		_viewport_highlight_town = t;
		MarkWholeScreenDirty();
	/* Mark tiles dirty for redrawing and clear town selection if deselecting highlight. */
	} else if (!sel && _viewport_highlight_town == t) {
		_viewport_highlight_town = nullptr;
		MarkWholeScreenDirty();
	}
	/* Redraw the currently selected town window */
	if (_viewport_highlight_town != nullptr) SetWindowDirty(WindowClass::TownView, _viewport_highlight_town->index);
}

/**
 * Cancel viewport vehicle following, and raise follow location widget if needed.
 * @param viewport_window Window of this viewport.
 */
void ViewportData::CancelFollow(const Window &viewport_window)
{
	if (this->follow_vehicle == VehicleID::Invalid()) return;

	if (viewport_window.window_class == WindowClass::MainWindow) {
		/* We're cancelling follow in the main viewport, so we need to check for a vehicle view window
		 * to raise the location follow widget. */
		Window *vehicle_window = FindWindowById(WindowClass::VehicleView, this->follow_vehicle);
		if (vehicle_window != nullptr) vehicle_window->RaiseWidgetWhenLowered(WID_VV_LOCATION);
	}

	this->dest_scrollpos_x = this->scrollpos_x;
	this->dest_scrollpos_y = this->scrollpos_y;
	this->follow_vehicle = VehicleID::Invalid();
}
