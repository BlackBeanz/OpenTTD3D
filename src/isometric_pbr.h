/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the
 * terms of the GNU General Public License version 2.
 */
#ifndef ISOMETRIC_PBR_H
#define ISOMETRIC_PBR_H

#include "table/isometric_materials.h"
#include <algorithm>
#include <cmath>

namespace IsometricPbr {

struct Vec {
	double x, y, z;
	Vec operator+(Vec b) const { return {x+b.x,y+b.y,z+b.z}; }
	Vec operator*(double s) const { return {x*s,y*s,z*s}; }
};
inline double Dot(Vec a, Vec b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
inline Vec Cross(Vec a, Vec b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
inline Vec Normalize(Vec v)
{
	const double l = std::sqrt(Dot(v,v));
	return l > 1e-9 ? v*(1.0/l) : Vec{0,0,1};
}
inline double Saturate(double x) { return std::clamp(x,0.0,1.0); }
inline double Linear(double x) { x /= 255.0; return x <= 0.04045 ? x/12.92 : std::pow((x+0.055)/1.055,2.4); }
inline uint8_t Srgb(double x)
{
	x = Saturate(x);
	return static_cast<uint8_t>(std::lround(255*(x <= 0.0031308 ? x*12.92 : 1.055*std::pow(x,1.0/2.4)-0.055)));
}
struct Rgb { uint8_t r,g,b; };

/** Cook-Torrance GGX direct light with Schlick Fresnel and Smith masking.
 * A constant sky term approximates indirect illumination; no environment map.
 * The existing world colour grade supplies the day/night exposure afterwards. */
inline Rgb Shade(Rgb albedo, const IsometricMaterials::PbrTexel &texel, Vec normal, Vec tangent, Vec light, double sun, bool water=false)
{
	const Vec v = Normalize({1,1,2});
	normal = Normalize(normal);
	tangent = Normalize(tangent + normal*(-Dot(tangent,normal)));
	const Vec bitangent = Normalize(Cross(normal,tangent));
	const Vec n = Normalize(normal + tangent*(texel.normal_x/127.0) + bitangent*(texel.normal_y/127.0));
	const Vec l = Normalize(light);
	const Vec h = Normalize(l+v);
	const double nl = Saturate(Dot(n,l)), nv = std::max(0.001,Saturate(Dot(n,v)));
	const double nh = Saturate(Dot(n,h)), vh = Saturate(Dot(v,h));
	const double r = std::max(0.12,texel.roughness/255.0);
	const double metal = texel.metallic/255.0, ao = texel.occlusion/255.0;
	const double a = r*r, a2 = a*a, d0 = nh*nh*(a2-1)+1;
	const double d = a2/(3.141592653589793*d0*d0);
	const double k = (r+1)*(r+1)/8;
	const double g = (nv/(nv*(1-k)+k))*(nl/(nl*(1-k)+k));
	const double fresnel = std::pow(1-vh,5);
	const double direct = 0.95*Saturate(sun*2);
	const Vec reflected=n*(2*Dot(n,v))+v*(-1);
	const double elevation=Saturate(reflected.z),daylight=Saturate(sun*2);
	const double water_fresnel=(0.045+0.955*std::pow(1-Saturate(Dot(n,v)),5))*0.8;
	const double glint=std::pow(Saturate(Dot(reflected,l)),64)*daylight*0.45;
	auto channel = [&](uint8_t c,double horizon_night,double horizon_day,double zenith_night,double zenith_day,double sun_colour) {
		const double base = Linear(c);
		const double f0 = 0.04*(1-metal)+base*metal;
		const double f = f0+(1-f0)*fresnel;
		const double diffuse = (1-f)*(1-metal)*base/3.141592653589793;
		const double spec = d*g*f/std::max(0.004,4*nv*nl);
		const double sky = base*(0.58+0.14*metal)*ao;
		double result=sky+(diffuse+spec)*nl*direct*3.141592653589793;
		if(water) {
			const double horizon=horizon_night+(horizon_day-horizon_night)*daylight;
			const double zenith=zenith_night+(zenith_day-zenith_night)*daylight;
			result=result*(1-water_fresnel)+(horizon+(zenith-horizon)*elevation)*water_fresnel+sun_colour*glint;
		}
		return Srgb(result);
	};
	return {channel(albedo.r,.025,.43,.008,.10,1),channel(albedo.g,.045,.60,.018,.31,.78),channel(albedo.b,.09,.74,.05,.66,.42)};
}
} // namespace IsometricPbr
#endif
