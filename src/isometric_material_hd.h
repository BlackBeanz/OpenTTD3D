/* OpenTTD experimental isometric renderer, GPL-2.0. */
#ifndef ISOMETRIC_MATERIAL_HD_H
#define ISOMETRIC_MATERIAL_HD_H
#include "table/isometric_materials.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace IsometricMaterials {
struct DetailTexel { float albedo,nx,ny,roughness,metallic,ao; };
inline constexpr int DetailMaterialCount=static_cast<int>(Surface::Concrete)+1;

/* Deterministic periodic value noise, sampled at true high resolution. */
inline float DetailHash(int x,int y,int seed)
{
	uint32_t n=static_cast<uint32_t>(x)*374761393u+static_cast<uint32_t>(y)*668265263u+static_cast<uint32_t>(seed)*2246822519u;
	n=(n^(n>>13))*1274126177u;
	return float((n^(n>>16))&65535u)/65535.f;
}
inline float DetailNoise(float u,float v,int cells,int seed)
{
	const float x=u*cells,y=v*cells;
	const int ix=static_cast<int>(std::floor(x)),iy=static_cast<int>(std::floor(y));
	float a=x-ix,b=y-iy;
	a=a*a*(3-2*a);b=b*b*(3-2*b);
	auto h=[&](int i,int j){return DetailHash((i%cells+cells)%cells,(j%cells+cells)%cells,seed);};
	return std::lerp(std::lerp(h(ix,iy),h(ix+1,iy),a),std::lerp(h(ix,iy+1),h(ix+1,iy+1),a),b);
}
inline float DetailFrac(float x){return x-std::floor(x);}
inline float DetailHeight(Surface s,float u,float v)
{
	constexpr float tau=6.28318530718f;
	const int seed=static_cast<int>(s)*31+13;
	const float coarse=DetailNoise(u,v,8,seed),fine=DetailNoise(u,v,32,seed+3),grain=DetailNoise(u,v,64,seed+7);
	const float noise=.45f*coarse+.35f*fine+.20f*grain;
	switch(s){
		case Surface::Brick:{
			const float row=std::floor(v*4);
			const float x=DetailFrac(u*4+row*.5f),y=DetailFrac(v*4);
			const float edge=std::min({x,1-x,y,1-y});
			return .25f+.58f*std::clamp(edge*18,0.f,1.f)+.13f*noise;
		}
		case Surface::Roof:{
			const float x=DetailFrac(u*5+std::floor(v*6)*.5f),y=DetailFrac(v*6);
			return .28f+.42f*std::sin(x*3.14159265f)*std::clamp(y*12,0.f,1.f)+.15f*noise;
		}
		case Surface::Wood:return .48f+.16f*std::sin(tau*(u*12+.18f*coarse))+.22f*noise;
		case Surface::Metal:return .50f+.12f*std::cos(tau*u*8)+.08f*noise;
		case Surface::PaintedMetal:return .55f+.07f*noise;
		case Surface::Water:return .5f+.22f*std::sin(tau*(u*3+v*2))+.12f*std::sin(tau*(u*5-v*3))+.08f*noise;
		case Surface::Field:return .48f+.28f*std::cos(tau*u*6)+.16f*noise;
		case Surface::Glass:case Surface::Solid:return .5f;
		case Surface::Grass:return .25f+.68f*noise;
		case Surface::Stone:return .22f+.72f*noise;
		case Surface::Snow:return .45f+.30f*noise;
		case Surface::Asphalt:return .40f+.36f*noise;
		default:return .25f+.65f*noise;
	}
}

/* Each texel carries continuous albedo scale and independent PBR channels.
 * Generate actual microdetail, not an enlarged copy of the 8x8 atlas. */
inline std::vector<DetailTexel> BakeDetail(Surface s,int size)
{
	if(size!=64 && size!=128)return {};
	std::vector<DetailTexel> out(static_cast<std::size_t>(size)*size);
	std::vector<float> heights(out.size());
	const auto p=Profile(s);
	for(int y=0;y<size;++y)for(int x=0;x<size;++x)
		heights[y*size+x]=DetailHeight(s,(x+.5f)/size,(y+.5f)/size);
	auto h=[&](int x,int y){return heights[((y+size)%size)*size+(x+size)%size];};
	for(int y=0;y<size;++y)for(int x=0;x<size;++x){
		const float z=h(x,y),delta=z-.5f;
		const float bump=p.bump/32.f*size/64.f;
		const float amplitude=s==Surface::Glass||s==Surface::Solid?0.f:s==Surface::PaintedMetal?.14f:.48f;
		out[y*size+x]={std::clamp(1+delta*amplitude,.65f,1.35f),
			std::clamp((h(x-1,y)-h(x+1,y))*bump,-.75f,.75f),
			std::clamp((h(x,y-1)-h(x,y+1))*bump,-.75f,.75f),
			std::clamp(p.roughness/255.f-delta*.14f,.08f,1.f),p.metallic/255.f,
			std::clamp(1-std::max(0.f,-delta)*p.cavity/90.f,.4f,1.f)};
	}
	return out;
}
inline std::vector<DetailTexel> DownsampleDetail(const std::vector<DetailTexel>& src,int size)
{
	if(size<2 || size%2 || src.size()!=static_cast<std::size_t>(size)*size)return {};
	const int half=size/2;
	std::vector<DetailTexel> out(static_cast<std::size_t>(half)*half);
	for(int y=0;y<half;++y)for(int x=0;x<half;++x){
		DetailTexel t{};
		for(int j=0;j<2;++j)for(int i=0;i<2;++i){
			const auto &v=src[(y*2+j)*size+x*2+i];
			t.albedo+=v.albedo*.25f;t.nx+=v.nx*.25f;t.ny+=v.ny*.25f;
			t.roughness+=v.roughness*.25f;t.metallic+=v.metallic*.25f;t.ao+=v.ao*.25f;
		}
		out[y*half+x]=t;
	}
	return out;
}
}
#endif
