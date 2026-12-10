/*
 * OpenTTD experimental isometric renderer, GPL-2.0.
 */
#include "stdafx.h"
#include "isometric_gpu.h"

#if defined(_WIN32) && defined(_MSC_VER)
#include "os/windows/win32.h"
#include "library_loader.h"
#include "palette_func.h"
#include "blitter/factory.hpp"
#include "table/isometric_materials.h"
#include <windows.h>
#include <wrl/client.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <algorithm>
#include <cmath>
#include <cstddef>

using Microsoft::WRL::ComPtr;

namespace {
constexpr char Shader[] = R"HLSL(
cbuffer Frame : register(b0) {
	float4 region; // x,y,width,height in physical pixels
	float4 sunlight; // direction xyz and solar elevation
	float4 options; // phase
};
Texture2D<float4> palette : register(t0);
Texture2D<float4> maps : register(t1);
Texture2D<float2> properties : register(t2);
struct Input {
	float2 p : POSITION;
	float2 uv : TEXCOORD0;
	float3 n : NORMAL;
	float3 t : TANGENT;
	float3 material : TEXCOORD1;
};
struct Vertex {
	float4 p : SV_POSITION;
	float2 uv : TEXCOORD0;
	nointerpolation float3 n : NORMAL;
	nointerpolation float3 t : TANGENT;
	nointerpolation float3 material : TEXCOORD1;
};
Vertex VS(Input i) {
	Vertex o;
	float2 q=(i.p-region.xy)/region.zw;
	o.p=float4(q.x*2-1,1-q.y*2,0.5,1);
	o.uv=i.uv; o.n=i.n; o.t=i.t; o.material=i.material;
	return o;
}
float3 linearize(float3 c) {
	return lerp(c/12.92,pow((c+0.055)/1.055,2.4),step(0.04045,c));
}
float3 encode(float3 c) {
	c=saturate(c);
	return lerp(c*12.92,1.055*pow(c,1.0/2.4)-0.055,step(0.0031308,c));
}
float3 safe_normal(float3 v,float3 fallback) {
	float len2=dot(v,v); return len2>1e-8?v*rsqrt(len2):fallback;
}
float4 PS(Vertex i) : SV_TARGET {
	int base=(int)i.material.x, mat=(int)i.material.y, mode=(int)i.material.z;
	if (mode==0) return float4(palette.Load(int3(base,0,0)).rgb,1);
	int2 uv=clamp((int2)i.uv,int2(0,0),int2(7,7));
	int texel=uv.y*8+uv.x;
	if (mat==11 && mode==2) texel=(texel+(int)options.x*9)&63;
	int3 addr=int3(texel&7,mat*8+texel/8,0);
	float4 m=maps.Load(addr);
	float2 prop=properties.Load(addr);
	float3 rgb=palette.Load(int3(clamp(base+(int)m.x,1,215),0,0)).rgb;
	if (mode==1) return float4(rgb,1);
	float3 N=safe_normal(i.n,float3(0,0,1));
	if (dot(N,float3(1,1,1))<0) N=-N;
	float3 T=safe_normal(i.t-N*dot(i.t,N),float3(1,0,0));
	float3 B=safe_normal(cross(N,T),float3(0,1,0));
	N=safe_normal(N+T*m.y+B*m.z,N);
	float3 L=safe_normal(sunlight.xyz,float3(0,0,1)), V=normalize(float3(1,1,1));
	float3 H=safe_normal(L+V,V);
	float nl=saturate(dot(N,L)), nv=max(0.001,saturate(dot(N,V)));
	float nh=saturate(dot(N,H)), vh=saturate(dot(V,H));
	float r=max(0.12,m.w), a=r*r, a2=a*a;
	float d0=nh*nh*(a2-1)+1;
	float D=a2/(3.14159265*d0*d0), k=(r+1)*(r+1)/8;
	float G=(nv/(nv*(1-k)+k))*(nl/(nl*(1-k)+k));
	float3 albedo=linearize(rgb), F0=lerp(float3(0.04,0.04,0.04),albedo,prop.x);
	float3 F=F0+(1-F0)*pow(1-vh,5);
	float3 diffuse=(1-F)*(1-prop.x)*albedo/3.14159265;
	float3 spec=D*G*F/max(0.004,4*nv*nl);
	float3 sky=albedo*(0.58+0.14*prop.x)*prop.y;
	return float4(encode(sky+(diffuse+spec)*nl*0.95*saturate(sunlight.w*2)*3.14159265),1);
}
)HLSL";

struct Frame { float region[4], light[4], options[4]; };
struct MapA { float offset,nx,ny,roughness; };
struct MapB { float metal,ao; };

class MeshDevice {
	LibraryLoader runtime{"d3d11.dll"};
	LibraryLoader compiler{"d3dcompiler_47.dll"};
	ComPtr<ID3D11Device> dev;
	ComPtr<ID3D11DeviceContext> ctx;
	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11InputLayout> layout;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11Buffer> vb, constants;
	ComPtr<ID3D11Texture2D> palette_texture, target, staging;
	ComPtr<ID3D11ShaderResourceView> palette_view, map_view, properties_view;
	ComPtr<ID3D11RenderTargetView> rtv;
	UINT capacity=0, width=0, height=0;
	bool tried=false, ready=false;

	bool Texture(UINT w,UINT h,DXGI_FORMAT format,const void *data,UINT pitch,
			ComPtr<ID3D11Texture2D> &texture,ComPtr<ID3D11ShaderResourceView> &view)
	{
		D3D11_TEXTURE2D_DESC d{};
		d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;d.Format=format;d.SampleDesc.Count=1;
		d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
		D3D11_SUBRESOURCE_DATA init{};init.pSysMem=data;init.SysMemPitch=pitch;
		return SUCCEEDED(dev->CreateTexture2D(&d,data?&init:nullptr,&texture)) &&
			SUCCEEDED(dev->CreateShaderResourceView(texture.Get(),nullptr,&view));
	}

	bool Init()
	{
		if (tried) return ready;
		tried=true;
		if (runtime.HasError() || compiler.HasError()) return false;
		auto create=static_cast<PFN_D3D11_CREATE_DEVICE>(runtime.GetFunction("D3D11CreateDevice"));
		auto compile=static_cast<pD3DCompile>(compiler.GetFunction("D3DCompile"));
		if (runtime.HasError() || compiler.HasError() || !create || !compile) return false;
		const D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
		if (FAILED(create(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,
				D3D11_SDK_VERSION,&dev,nullptr,&ctx))) return false;
		ComPtr<ID3DBlob> vcode,pcode,errors;
		if (FAILED(compile(Shader,sizeof(Shader)-1,nullptr,nullptr,nullptr,"VS","vs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&vcode,&errors))) return false;
		errors.Reset();
		if (FAILED(compile(Shader,sizeof(Shader)-1,nullptr,nullptr,nullptr,"PS","ps_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&pcode,&errors))) return false;
		if (FAILED(dev->CreateVertexShader(vcode->GetBufferPointer(),vcode->GetBufferSize(),nullptr,&vs)) ||
				FAILED(dev->CreatePixelShader(pcode->GetBufferPointer(),pcode->GetBufferSize(),nullptr,&ps))) return false;
		const D3D11_INPUT_ELEMENT_DESC elements[]{
			{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,16,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TANGENT",0,DXGI_FORMAT_R32G32B32_FLOAT,0,28,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",1,DXGI_FORMAT_R32G32B32_FLOAT,0,40,D3D11_INPUT_PER_VERTEX_DATA,0}
		};
		static_assert(sizeof(IsometricGpuVertex)==52);
		if (FAILED(dev->CreateInputLayout(elements,5,vcode->GetBufferPointer(),vcode->GetBufferSize(),&layout))) return false;
		D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
		if (FAILED(dev->CreateRasterizerState(&rd,&raster))) return false;
		D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Frame);cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
		if (FAILED(dev->CreateBuffer(&cb,nullptr,&constants))) return false;
		using namespace IsometricMaterials;
		std::array<MapA,PbrAtlas.size()*64> a{};
		std::array<MapB,PbrAtlas.size()*64> b{};
		for (size_t m=0;m<PbrAtlas.size();++m) for (size_t t=0;t<64;++t) {
			const auto &p=PbrAtlas[m][t];
			a[m*64+t]={float(p.albedo),p.normal_x/127.f,p.normal_y/127.f,p.roughness/255.f};
			b[m*64+t]={p.metallic/255.f,p.occlusion/255.f};
		}
		ComPtr<ID3D11Texture2D> mtex,btex;
		if (!Texture(256,1,DXGI_FORMAT_R32G32B32A32_FLOAT,nullptr,0,palette_texture,palette_view) ||
				!Texture(8,static_cast<UINT>(PbrAtlas.size()*8),DXGI_FORMAT_R32G32B32A32_FLOAT,a.data(),8*sizeof(MapA),mtex,map_view) ||
				!Texture(8,static_cast<UINT>(PbrAtlas.size()*8),DXGI_FORMAT_R32G32_FLOAT,b.data(),8*sizeof(MapB),btex,properties_view)) return false;
		ready=true;
		Debug(Facility::Driver,Severity::Error,"Isometric GPU: D3D11 hardware mesh/PBR backend initialized");
		return true;
	}

	bool Resources(UINT w,UINT h,UINT count)
	{
		if (count>capacity) {
			vb.Reset();capacity=0;
			D3D11_BUFFER_DESC d{};d.ByteWidth=std::max<UINT>(count,4096)*sizeof(IsometricGpuVertex);
			d.Usage=D3D11_USAGE_DYNAMIC;d.BindFlags=D3D11_BIND_VERTEX_BUFFER;d.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
			if (FAILED(dev->CreateBuffer(&d,nullptr,&vb))) return false;
			capacity=std::max<UINT>(count,4096);
		}
		if (w<=width && h<=height && target && staging && rtv) return true;
		width=height=0;rtv.Reset();target.Reset();staging.Reset();
		/* Bucket dimensions so pans do not recreate resources each time. */
		const UINT tw=(w+127)&~127u, th=(h+127)&~127u;
		D3D11_TEXTURE2D_DESC d{};d.Width=tw;d.Height=th;d.MipLevels=1;d.ArraySize=1;
		d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_RENDER_TARGET;
		if (FAILED(dev->CreateTexture2D(&d,nullptr,&target)) ||
				FAILED(dev->CreateRenderTargetView(target.Get(),nullptr,&rtv))) return false;
		d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
		if (FAILED(dev->CreateTexture2D(&d,nullptr,&staging))) return false;
		width=tw;height=th;return true;
	}

public:
	bool Draw(std::span<const IsometricGpuVertex> verts,const DrawPixelInfo &dpi,IsometricGpuLight light,int phase)
	{
		if (verts.empty() || verts.size()%3 || dpi.width<=0 || dpi.height<=0 || verts.size()>1000000) return false;
		float minx=verts.front().x,miny=verts.front().y,maxx=minx,maxy=miny;
		for (const auto &v:verts) {
			minx=std::min(minx,v.x);miny=std::min(miny,v.y);maxx=std::max(maxx,v.x);maxy=std::max(maxy,v.y);
		}
		const int x0=std::clamp(static_cast<int>(std::floor(minx)),0,dpi.width);
		const int y0=std::clamp(static_cast<int>(std::floor(miny)),0,dpi.height);
		const int x1=std::clamp(static_cast<int>(std::ceil(maxx)),0,dpi.width);
		const int y1=std::clamp(static_cast<int>(std::ceil(maxy)),0,dpi.height);
		if (x1<=x0 || y1<=y0) return true;
		const UINT w=x1-x0,h=y1-y0;
		if (w>8192 || h>8192 || !Init() || !Resources(w,h,static_cast<UINT>(verts.size()))) return false;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(ctx->Map(vb.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped))) return false;
		std::memcpy(mapped.pData,verts.data(),verts.size_bytes());ctx->Unmap(vb.Get(),0);
		std::array<std::array<float,4>,256> palette{};
		for (size_t i=0;i<palette.size();++i) {
			const auto c=_cur_palette.palette[i];palette[i]={c.r/255.f,c.g/255.f,c.b/255.f,1};
		}
		ctx->UpdateSubresource(palette_texture.Get(),0,nullptr,palette.data(),sizeof(palette),0);
		const Frame frame{{float(x0),float(y0),float(w),float(h)},{light.x,light.y,light.z,light.sun},{float(phase),0,0,0}};
		ctx->UpdateSubresource(constants.Get(),0,nullptr,&frame,0,0);
		const float clear[4]{};
		ctx->ClearRenderTargetView(rtv.Get(),clear);
		ID3D11RenderTargetView *view=rtv.Get();ctx->OMSetRenderTargets(1,&view,nullptr);
		D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&vp);ctx->RSSetState(raster.Get());
		const UINT stride=sizeof(IsometricGpuVertex),offset=0;ID3D11Buffer *buffer=vb.Get(),*cb=constants.Get();
		ctx->IASetInputLayout(layout.Get());ctx->IASetVertexBuffers(0,1,&buffer,&stride,&offset);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(ps.Get(),nullptr,0);
		ctx->VSSetConstantBuffers(0,1,&cb);ctx->PSSetConstantBuffers(0,1,&cb);
		ID3D11ShaderResourceView *srvs[]{palette_view.Get(),map_view.Get(),properties_view.Get()};
		ctx->PSSetShaderResources(0,3,srvs);ctx->Draw(static_cast<UINT>(verts.size()),0);
		ctx->OMSetRenderTargets(0,nullptr,nullptr);
		const D3D11_BOX box{0,0,0,w,h,1};
		ctx->CopySubresourceRegion(staging.Get(),0,0,0,0,target.Get(),0,&box);
		if (FAILED(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped))) { ready=false;return false; }
		/* GPU target uses BGRA, the native Colour channel ordering. Transparent
		 * gaps retain the already-rendered game buffer, including sprite data. */
		static_assert(sizeof(Colour)==4);
		auto *blitter=BlitterFactory::GetCurrentBlitter();
		for (UINT y=0;y<h;++y) {
			const auto *row=reinterpret_cast<const Colour *>(static_cast<const uint8_t *>(mapped.pData)+y*mapped.RowPitch);
			UINT x=0;
			while (x<w) {
				while (x<w && row[x].a==0) ++x;
				const UINT start=x;
				while (x<w && row[x].a!=0) ++x;
				if (x>start) blitter->CopyMaterialSpan(blitter->MoveTo(dpi.dst_ptr,x0+start,y0+y),row+start,x-start);
			}
		}
		ctx->Unmap(staging.Get(),0);
		return true;
	}
};
} // namespace

bool DrawIsometricGpuBatch(std::span<const IsometricGpuVertex> vertices,const DrawPixelInfo &dpi,IsometricGpuLight light,int phase)
{
	static MeshDevice device;
	return device.Draw(vertices,dpi,light,phase);
}
#else
bool DrawIsometricGpuBatch(std::span<const IsometricGpuVertex>,const DrawPixelInfo &,IsometricGpuLight,int)
{
	return false;
}
#endif
