/* Standalone high-resolution material validation, C++20. */
#include "../src/isometric_material_hd.h"
#include <cassert>
#include <iostream>

int main()
{
	using namespace IsometricMaterials;
	for(int size:{64,128}) {
		for(int m=0;m<DetailMaterialCount;++m) {
			const auto s=static_cast<Surface>(m);
			auto data=BakeDetail(s,size);
			const auto repeat=BakeDetail(s,size);
			assert(data.size()==static_cast<std::size_t>(size)*size);
			bool variation=false;
			for(std::size_t i=0;i<data.size();++i) {
				const auto &t=data[i];
				assert(std::isfinite(t.albedo)&&std::isfinite(t.nx)&&std::isfinite(t.ny));
				assert(t.albedo>=.65f&&t.albedo<=1.35f);
				assert(std::abs(t.nx)<=.75f&&std::abs(t.ny)<=.75f);
				assert(t.roughness>=.08f&&t.roughness<=1);
				assert(t.metallic>=0&&t.metallic<=1&&t.ao>=.4f&&t.ao<=1);
				assert(t.albedo==repeat[i].albedo&&t.nx==repeat[i].nx&&t.ny==repeat[i].ny);
				variation|=std::abs(t.albedo-data.front().albedo)>0.001f;
			}
			if(s!=Surface::Glass&&s!=Surface::Solid)assert(variation);
			for(int side=size;side>1;side/=2) {
				data=DownsampleDetail(data,side);
				assert(data.size()==static_cast<std::size_t>(side/2)*(side/2));
			}
			assert(data.size()==1);
		}
	}
	assert(BakeDetail(Surface::Grass,32).empty());
	assert(DownsampleDetail({},64).empty());
	std::cout<<"64/128 material generation and mip chains passed\n";
}
