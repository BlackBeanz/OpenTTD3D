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
#include "isometric_material_hd.h"
#include "debug.h"
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <bit>
#include <vector>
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
	float4 options; // phase, shadow enabled, sky reflection enabled
	float4 shadow_bounds; // light-plane min x,y and inverse spans
	float4 shadow_projection; // light x/z,y/z, max z, inverse depth span
};
Texture2D<float4> palette : register(t0);
Texture2DArray<float4> maps : register(t1);
Texture2DArray<float2> properties : register(t2);
SamplerState material_sampler : register(s0);
Texture2D<float> shadow_map : register(t3);
struct Input {
	float2 p : POSITION;
	float2 uv : TEXCOORD0;
	float3 n : NORMAL;
	float3 t : TANGENT;
	float3 material : TEXCOORD1;
	float depth : TEXCOORD2;
	float4 world : TEXCOORD3;
};
struct Vertex {
	float4 p : SV_POSITION;
	float2 uv : TEXCOORD0;
	nointerpolation float3 n : NORMAL;
	nointerpolation float3 t : TANGENT;
	nointerpolation float3 material : TEXCOORD1;
	float3 world : TEXCOORD3;
	nointerpolation float receives_shadow : TEXCOORD4;
};
Vertex VS(Input i) {
	Vertex o;
	float2 q=(i.p-region.xy)/region.zw;
	o.p=float4(q.x*2-1,1-q.y*2,i.depth,1);
	o.uv=i.uv; o.n=i.n; o.t=i.t; o.material=i.material;
	o.world=i.world.xyz; o.receives_shadow=i.world.w;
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
float shadow_visibility(float3 p) {
	float2 uv=(p.xy-p.z*shadow_projection.xy-shadow_bounds.xy)*shadow_bounds.zw;
	uv.y=1-uv.y;
	float d=(shadow_projection.z-p.z)*shadow_projection.w;
	if(any(uv<0)||any(uv>=1)||d<0||d>1)return 1;
	int2 pixel=int2(uv*1024);
	float visible=0;
	[unroll] for(int y=-1;y<=1;y++) [unroll] for(int x=-1;x<=1;x++){
		int2 at=clamp(pixel+int2(x,y),int2(0,0),int2(1023,1023));
		visible+=(d-1.5*shadow_projection.w<=shadow_map.Load(int3(at,0)))?1:0;
	}
	return lerp(0.22,1,visible/9);
}
float4 PS(Vertex i) : SV_TARGET {
	int base=(int)i.material.x, mat=(int)i.material.y, mode=(int)i.material.z;
	if (mode==0) return float4(palette.Load(int3(base,0,0)).rgb,1);
	float2 uv=i.uv;
	if (mat==11 && mode==2) uv+=float2(options.x/48.0,options.x/24.0);
	float4 m=maps.Sample(material_sampler,float3(uv,mat));
	float2 prop=properties.Sample(material_sampler,float3(uv,mat));
	float3 rgb=saturate(palette.Load(int3(base,0,0)).rgb*m.x);
	if (mode==1) return float4(rgb,1);
	float3 N=safe_normal(i.n,float3(0,0,1));
	if (dot(N,float3(1,1,1))<0) N=-N;
	float3 T=safe_normal(i.t-N*dot(i.t,N),float3(1,0,0));
	float3 B=safe_normal(cross(N,T),float3(0,1,0));
	N=safe_normal(N+T*m.y+B*m.z,N);
	float3 L=safe_normal(sunlight.xyz,float3(0,0,1)), V=normalize(float3(1,1,2));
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
	float visibility=1;
	if(options.y>0.5 && i.receives_shadow>0.5)visibility=shadow_visibility(i.world);
	float3 result=sky+(diffuse+spec)*nl*0.95*saturate(sunlight.w*2)*3.14159265*visibility;
	// Animated Fresnel sky/sun reflection, not a scene reflection pass.
	if(mat==11 && options.z>0.5) {
		float3 R=reflect(-V,N);
		float elevation=saturate(R.z);
		float daylight=saturate(sunlight.w*2);
		float3 horizon=lerp(float3(.025,.045,.09),float3(.43,.60,.74),daylight);
		float3 zenith=lerp(float3(.008,.018,.05),float3(.10,.31,.66),daylight);
		float3 reflected=lerp(horizon,zenith,elevation);
		float glint=pow(saturate(dot(R,L)),64)*daylight;
		float fresnelWater=.045+.955*pow(1-saturate(dot(N,V)),5);
		result=lerp(result,reflected,fresnelWater*.8)+float3(1,.78,.42)*glint*.45;
	}
	return float4(encode(result),1);
}
)HLSL";

struct Frame { float region[4], light[4], options[4], shadow_bounds[4], shadow_projection[4]; };
constexpr char ShadowShader[]=R"HLSL(
float4 VS(float3 p:POSITION):SV_POSITION { return float4(p,1); }
)HLSL";
struct MapA { float albedo,nx,ny,roughness; };
struct MapB { float metal,ao; };

class MeshDevice {
	LibraryLoader runtime{"d3d11.dll"};
	LibraryLoader compiler{"d3dcompiler_47.dll"};
	ComPtr<ID3D11Device> dev;
	ComPtr<ID3D11DeviceContext> ctx;
	ComPtr<ID3D11VertexShader> vs,shadow_vs;
	ComPtr<ID3D11InputLayout> shadow_layout;
	ComPtr<ID3D11Buffer> shadow_vb;
	ComPtr<ID3D11Texture2D> shadow_texture;
	ComPtr<ID3D11DepthStencilView> shadow_dsv;
	ComPtr<ID3D11ShaderResourceView> shadow_srv;
	std::array<float,4> shadow_bounds{},shadow_projection{};
	UINT shadow_capacity=0;
	bool shadow_active=false,shadow_tried=false;
	std::vector<IsometricShadowVertex> shadow_source;
	IsometricGpuLight shadow_light{};
	uint64_t shadow_generation=0;
	ComPtr<ID3D11PixelShader> ps;
	ComPtr<ID3D11InputLayout> layout;
	ComPtr<ID3D11RasterizerState> raster;
	ComPtr<ID3D11DepthStencilState> depth_state;
	ComPtr<ID3D11Texture2D> depth_texture;
	ComPtr<ID3D11DepthStencilView> depth_view;
	ComPtr<ID3D11SamplerState> sampler;
	ComPtr<ID3D11Buffer> vb, constants;
	ComPtr<ID3D11Texture2D> palette_texture, target, staging;
	ComPtr<ID3D11ShaderResourceView> palette_view, map_view, properties_view;
	ComPtr<ID3D11RenderTargetView> rtv;
	UINT capacity=0, width=0, height=0;
	bool tried=false, ready=false;

	/* Exact bounded cache of completed GPU batches. Camera translations can
	 * reuse a batch when local geometry, lighting, clip and palette agree.
	 * This is not a persistent world mesh or a direct presentation path. */
	struct CachedBatch {
		uint64_t hash=0,shadow_id=0;
		UINT w=0,h=0;
		int phase=0;
		std::array<uint32_t,256> colours{};
		std::vector<IsometricGpuVertex> verts;
		std::vector<Colour> pixels;
		size_t Bytes() const { return verts.size()*sizeof(IsometricGpuVertex)+pixels.size()*sizeof(Colour)+sizeof(CachedBatch); }
	};
	static constexpr size_t CACHE_LIMIT=48u*1024u*1024u;
	static constexpr size_t CACHE_ENTRIES=24;
	std::vector<CachedBatch> cache;
	std::vector<IsometricGpuVertex> normalized;
	size_t cache_bytes=0;
	uint64_t cache_hits=0,cache_misses=0;
	uint64_t readback_count=0,readback_pixels=0;
	double readback_ms=0,upload_ms=0,composite_ms=0;

	static uint64_t HashWord(uint64_t h,uint32_t value)
	{
		return (h^value)*1099511628211ull;
	}

	static void Composite(const DrawPixelInfo &dpi,int x0,int y0,UINT w,UINT h,const void *pixels,size_t pitch)
	{
		auto *blitter=BlitterFactory::GetCurrentBlitter();
		for (UINT y=0;y<h;++y) {
			const auto *row=reinterpret_cast<const Colour *>(static_cast<const uint8_t *>(pixels)+y*pitch);
			UINT x=0;
			while (x<w) {
				while (x<w && row[x].a==0) ++x;
				const UINT start=x;
				while (x<w && row[x].a!=0) ++x;
				if (x>start) blitter->CopyMaterialSpan(blitter->MoveTo(dpi.dst_ptr,x0+start,y0+y),row+start,x-start);
			}
		}
	}

	void ReportCache()
	{
		static const bool stats=std::getenv("OPENTTD_GPU_STATS")!=nullptr;
		if(stats && (cache_hits+cache_misses)%120==0)
			Debug(Facility::Driver,Severity::Error,"Isometric GPU cache: hits={} misses={} entries={} KiB={}",cache_hits,cache_misses,cache.size(),cache_bytes/1024);
	}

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

	/* Texture-array slices isolate material mip chains, preventing atlas bleed. */
	bool CreateDetailMaps()
	{
		using namespace IsometricMaterials;
		const UINT size=std::getenv("OPENTTD_TEXTURE_128")!=nullptr?128:64;
		const UINT levels=size==128?8:7;
		const UINT count=DetailMaterialCount*levels;
		std::vector<std::vector<MapA>> a(count);
		std::vector<std::vector<MapB>> b(count);
		std::vector<D3D11_SUBRESOURCE_DATA> ad(count),bd(count);
		for (UINT m=0;m<DetailMaterialCount;++m) {
			auto texels=BakeDetail(static_cast<Surface>(m),size);
			UINT side=size;
			for (UINT mip=0;mip<levels;++mip) {
				const UINT sub=D3D11CalcSubresource(mip,m,levels);
				a[sub].reserve(texels.size());b[sub].reserve(texels.size());
				for (const auto &t:texels) {
					a[sub].push_back({t.albedo,t.nx,t.ny,t.roughness});
					b[sub].push_back({t.metallic,t.ao});
				}
				ad[sub].pSysMem=a[sub].data();ad[sub].SysMemPitch=side*sizeof(MapA);
				bd[sub].pSysMem=b[sub].data();bd[sub].SysMemPitch=side*sizeof(MapB);
				if(side>1)texels=DownsampleDetail(texels,side);
				side/=2;
			}
		}
		D3D11_TEXTURE2D_DESC d{};
		d.Width=size;d.Height=size;d.MipLevels=levels;d.ArraySize=DetailMaterialCount;
		d.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;d.SampleDesc.Count=1;
		d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
		ComPtr<ID3D11Texture2D> atex,btex;
		if (FAILED(dev->CreateTexture2D(&d,ad.data(),&atex)) || FAILED(dev->CreateShaderResourceView(atex.Get(),nullptr,&map_view)))return false;
		d.Format=DXGI_FORMAT_R32G32_FLOAT;
		if (FAILED(dev->CreateTexture2D(&d,bd.data(),&btex)) || FAILED(dev->CreateShaderResourceView(btex.Get(),nullptr,&properties_view)))return false;
		D3D11_SAMPLER_DESC sd{};
		sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;
		sd.ComparisonFunc=D3D11_COMPARISON_NEVER;sd.MaxAnisotropy=1;sd.MaxLOD=D3D11_FLOAT32_MAX;
		if(FAILED(dev->CreateSamplerState(&sd,&sampler)))return false;
		Debug(Facility::Driver,Severity::Error,"Isometric GPU: {}x{} PBR materials, {} mip levels",size,size,levels);
		return true;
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
		if (FAILED(compile(Shader,sizeof(Shader)-1,nullptr,nullptr,nullptr,"VS","vs_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&vcode,&errors))) {
			if(errors) Debug(Facility::Driver,Severity::Error,"Isometric GPU VS: {}",static_cast<const char *>(errors->GetBufferPointer()));
			return false;
		}
		errors.Reset();
		if (FAILED(compile(Shader,sizeof(Shader)-1,nullptr,nullptr,nullptr,"PS","ps_5_0",D3DCOMPILE_ENABLE_STRICTNESS,0,&pcode,&errors))) {
			if(errors) Debug(Facility::Driver,Severity::Error,"Isometric GPU PS: {}",static_cast<const char *>(errors->GetBufferPointer()));
			return false;
		}
		if (FAILED(dev->CreateVertexShader(vcode->GetBufferPointer(),vcode->GetBufferSize(),nullptr,&vs)) ||
				FAILED(dev->CreatePixelShader(pcode->GetBufferPointer(),pcode->GetBufferSize(),nullptr,&ps))) return false;
		const D3D11_INPUT_ELEMENT_DESC elements[]{
			{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,16,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TANGENT",0,DXGI_FORMAT_R32G32B32_FLOAT,0,28,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",1,DXGI_FORMAT_R32G32B32_FLOAT,0,40,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",2,DXGI_FORMAT_R32_FLOAT,0,52,D3D11_INPUT_PER_VERTEX_DATA,0},
			{"TEXCOORD",3,DXGI_FORMAT_R32G32B32A32_FLOAT,0,56,D3D11_INPUT_PER_VERTEX_DATA,0}
		};
		static_assert(sizeof(IsometricGpuVertex)==72);
		if (FAILED(dev->CreateInputLayout(elements,7,vcode->GetBufferPointer(),vcode->GetBufferSize(),&layout))) return false;
		D3D11_RASTERIZER_DESC rd{};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
		if (FAILED(dev->CreateRasterizerState(&rd,&raster))) return false;
		D3D11_DEPTH_STENCIL_DESC ds{};ds.DepthEnable=TRUE;ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;ds.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
		ds.StencilReadMask=D3D11_DEFAULT_STENCIL_READ_MASK;ds.StencilWriteMask=D3D11_DEFAULT_STENCIL_WRITE_MASK;
		ds.FrontFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS};ds.BackFace=ds.FrontFace;
		if (FAILED(dev->CreateDepthStencilState(&ds,&depth_state))) return false;
		D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Frame);cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
		if (FAILED(dev->CreateBuffer(&cb,nullptr,&constants))) return false;
		if (!Texture(256,1,DXGI_FORMAT_R32G32B32A32_FLOAT,nullptr,0,palette_texture,palette_view) || !CreateDetailMaps()) return false;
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
		if (w<=width && h<=height && target && staging && rtv && depth_view) return true;
		width=height=0;rtv.Reset();target.Reset();staging.Reset();depth_view.Reset();depth_texture.Reset();
		/* Bucket dimensions so pans do not recreate resources each time. */
		const UINT tw=(w+127)&~127u, th=(h+127)&~127u;
		D3D11_TEXTURE2D_DESC d{};d.Width=tw;d.Height=th;d.MipLevels=1;d.ArraySize=1;
		d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_RENDER_TARGET;
		if (FAILED(dev->CreateTexture2D(&d,nullptr,&target)) ||
				FAILED(dev->CreateRenderTargetView(target.Get(),nullptr,&rtv))) return false;
		d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
		if (FAILED(dev->CreateTexture2D(&d,nullptr,&staging))) return false;
		d.Format=DXGI_FORMAT_D32_FLOAT;d.Usage=D3D11_USAGE_DEFAULT;d.CPUAccessFlags=0;d.BindFlags=D3D11_BIND_DEPTH_STENCIL;
		if(FAILED(dev->CreateTexture2D(&d,nullptr,&depth_texture)) || FAILED(dev->CreateDepthStencilView(depth_texture.Get(),nullptr,&depth_view)))return false;
		width=tw;height=th;return true;
	}

	bool InitShadow()
	{
		if(shadow_tried)return shadow_vs && shadow_layout && shadow_dsv && shadow_srv;
		shadow_tried=true;
		auto compile=static_cast<pD3DCompile>(compiler.GetFunction("D3DCompile"));
		if(!compile)return false;
		ComPtr<ID3DBlob> code,errors;
		if(FAILED(compile(ShadowShader,sizeof(ShadowShader)-1,nullptr,nullptr,nullptr,"VS","vs_5_0",0,0,&code,&errors)))return false;
		if(FAILED(dev->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shadow_vs)))return false;
		const D3D11_INPUT_ELEMENT_DESC element{"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0};
		if(FAILED(dev->CreateInputLayout(&element,1,code->GetBufferPointer(),code->GetBufferSize(),&shadow_layout)))return false;
		D3D11_TEXTURE2D_DESC d{};d.Width=d.Height=1024;d.MipLevels=d.ArraySize=1;d.Format=DXGI_FORMAT_R32_TYPELESS;
		d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE;
		if(FAILED(dev->CreateTexture2D(&d,nullptr,&shadow_texture)))return false;
		D3D11_DEPTH_STENCIL_VIEW_DESC dv{};dv.Format=DXGI_FORMAT_D32_FLOAT;dv.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
		if(FAILED(dev->CreateDepthStencilView(shadow_texture.Get(),&dv,&shadow_dsv)))return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC sv{};sv.Format=DXGI_FORMAT_R32_FLOAT;sv.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;sv.Texture2D.MipLevels=1;
		return SUCCEEDED(dev->CreateShaderResourceView(shadow_texture.Get(),&sv,&shadow_srv));
	}
public:
	bool PrepareShadow(std::span<const IsometricShadowVertex> source,IsometricGpuLight light)
	{
		shadow_active=false;
		if(source.empty() || source.size()%3 || source.size()>300000 || light.sun<=.12f || !Init() || !InitShadow())return false;
		static_assert(sizeof(IsometricShadowVertex)==12);
		if(shadow_source.size()==source.size() && light.x==shadow_light.x && light.y==shadow_light.y && light.z==shadow_light.z && light.sun==shadow_light.sun &&
			std::memcmp(source.data(),shadow_source.data(),source.size_bytes())==0) {shadow_active=true;return true;}
		shadow_source.clear();
		const float sx=light.x/std::max(.25f,light.z),sy=light.y/std::max(.25f,light.z);
		float minx=source[0].x-sx*source[0].z,maxx=minx,miny=source[0].y-sy*source[0].z,maxy=miny;
		float minz=source[0].z,maxz=minz;
		for(const auto &p:source) {
			const float x=p.x-sx*p.z,y=p.y-sy*p.z;
			minx=std::min(minx,x);maxx=std::max(maxx,x);miny=std::min(miny,y);maxy=std::max(maxy,y);
			minz=std::min(minz,p.z);maxz=std::max(maxz,p.z);
		}
		minx-=32;miny-=32;maxx+=32;maxy+=32;minz-=64;maxz+=4;
		shadow_bounds={minx,miny,1/(maxx-minx),1/(maxy-miny)};
		shadow_projection={sx,sy,maxz,1/(maxz-minz)};
		if(source.size()>shadow_capacity) {
			shadow_vb.Reset();shadow_capacity=0;
			D3D11_BUFFER_DESC d{};d.ByteWidth=static_cast<UINT>(source.size()*sizeof(IsometricShadowVertex));d.Usage=D3D11_USAGE_DYNAMIC;
			d.BindFlags=D3D11_BIND_VERTEX_BUFFER;d.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
			if(FAILED(dev->CreateBuffer(&d,nullptr,&shadow_vb)))return false;
			shadow_capacity=static_cast<UINT>(source.size());
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if(FAILED(ctx->Map(shadow_vb.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
		auto *out=static_cast<IsometricShadowVertex *>(mapped.pData);
		for(const auto &p:source)*out++={2*(p.x-sx*p.z-minx)*shadow_bounds[2]-1,
			2*(p.y-sy*p.z-miny)*shadow_bounds[3]-1,(maxz-p.z)*shadow_projection[3]};
		ctx->Unmap(shadow_vb.Get(),0);
		ID3D11ShaderResourceView *none=nullptr;ctx->PSSetShaderResources(3,1,&none);
		ctx->OMSetRenderTargets(0,nullptr,shadow_dsv.Get());
		ctx->ClearDepthStencilView(shadow_dsv.Get(),D3D11_CLEAR_DEPTH,1,0);
		ctx->OMSetDepthStencilState(depth_state.Get(),0);
		D3D11_VIEWPORT vp{0,0,1024,1024,0,1};ctx->RSSetViewports(1,&vp);ctx->RSSetState(raster.Get());
		UINT stride=sizeof(IsometricShadowVertex),offset=0;ID3D11Buffer *buf=shadow_vb.Get();
		ctx->IASetInputLayout(shadow_layout.Get());ctx->IASetVertexBuffers(0,1,&buf,&stride,&offset);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(shadow_vs.Get(),nullptr,0);ctx->PSSetShader(nullptr,nullptr,0);
		ctx->Draw(static_cast<UINT>(source.size()),0);ctx->OMSetRenderTargets(0,nullptr,nullptr);
		shadow_source.assign(source.begin(),source.end());shadow_light=light;++shadow_generation;
		shadow_active=true;
		return true;
	}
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
		if (w>8192 || h>8192 || !Init()) return false;
		static const bool cache_disabled=std::getenv("OPENTTD_NO_GPU_CACHE")!=nullptr;
		const size_t estimated=verts.size_bytes()+size_t(w)*h*sizeof(Colour)+sizeof(CachedBatch);
		const bool receives=shadow_active && std::any_of(verts.begin(),verts.end(),[](const auto &v){return v.receives_shadow>.5f && v.mode==2.f;});
		const uint64_t shadow_id=receives?shadow_generation:0;
		const bool cacheable=!cache_disabled && estimated<=CACHE_LIMIT/3;
		std::array<uint32_t,256> used_colours{};
		uint64_t hash=1469598103934665603ull;
		if(cacheable) {
			normalized.assign(verts.begin(),verts.end());
			hash=HashWord(HashWord(HashWord(hash,w),h),static_cast<uint32_t>(phase));
			hash=HashWord(HashWord(hash,static_cast<uint32_t>(shadow_id)),static_cast<uint32_t>(shadow_id>>32));
			for(auto &v:normalized) {
				v.x-=float(x0);v.y-=float(y0);
				if(!receives || v.receives_shadow<.5f){v.wx=v.wy=v.wz=0;}
				used_colours[static_cast<size_t>(v.palette)]=_cur_palette.palette[static_cast<size_t>(v.palette)].data;
				const auto words=std::bit_cast<std::array<uint32_t,18>>(v);
				for(uint32_t word:words)hash=HashWord(hash,word);
			}
			for(uint32_t colour:used_colours)hash=HashWord(hash,colour);
			for(size_t i=0;i<cache.size();++i) {
				const auto &e=cache[i];
				if(e.hash!=hash || e.shadow_id!=shadow_id || e.w!=w || e.h!=h || e.phase!=phase || e.colours!=used_colours ||
						e.verts.size()!=normalized.size() || std::memcmp(e.verts.data(),normalized.data(),verts.size_bytes())!=0)continue;
				Composite(dpi,x0,y0,w,h,e.pixels.data(),size_t(w)*sizeof(Colour));
				/* Move accessed entry to the newest end. */
				std::rotate(cache.begin()+i,cache.begin()+i+1,cache.end());
				++cache_hits;ReportCache();
				return true;
			}
			++cache_misses;
		}
		using Clock=std::chrono::steady_clock;
		const auto upload_start=Clock::now();
		if(!Resources(w,h,static_cast<UINT>(verts.size())))return false;
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(ctx->Map(vb.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&mapped))) return false;
		std::memcpy(mapped.pData,verts.data(),verts.size_bytes());ctx->Unmap(vb.Get(),0);
		upload_ms+=std::chrono::duration<double,std::milli>(Clock::now()-upload_start).count();
		std::array<std::array<float,4>,256> palette{};
		for (size_t i=0;i<palette.size();++i) {
			const auto c=_cur_palette.palette[i];palette[i]={c.r/255.f,c.g/255.f,c.b/255.f,1};
		}
		ctx->UpdateSubresource(palette_texture.Get(),0,nullptr,palette.data(),sizeof(palette),0);
		static const bool reflection_disabled=std::getenv("OPENTTD_NO_WATER_REFLECTIONS")!=nullptr;
		Frame frame{{float(x0),float(y0),float(w),float(h)},{light.x,light.y,light.z,light.sun},{float(phase),shadow_active?1.f:0.f,reflection_disabled?0.f:1.f,0},{},{}};
		std::copy(shadow_bounds.begin(),shadow_bounds.end(),frame.shadow_bounds);
		std::copy(shadow_projection.begin(),shadow_projection.end(),frame.shadow_projection);
		ctx->UpdateSubresource(constants.Get(),0,nullptr,&frame,0,0);
		const float clear[4]{};
		ctx->ClearRenderTargetView(rtv.Get(),clear);
		ctx->ClearDepthStencilView(depth_view.Get(),D3D11_CLEAR_DEPTH,1.f,0);
		ID3D11RenderTargetView *view=rtv.Get();ctx->OMSetRenderTargets(1,&view,depth_view.Get());
		ctx->OMSetDepthStencilState(depth_state.Get(),0);
		D3D11_VIEWPORT vp{0,0,float(w),float(h),0,1};ctx->RSSetViewports(1,&vp);ctx->RSSetState(raster.Get());
		const UINT stride=sizeof(IsometricGpuVertex),offset=0;ID3D11Buffer *buffer=vb.Get(),*cb=constants.Get();
		ctx->IASetInputLayout(layout.Get());ctx->IASetVertexBuffers(0,1,&buffer,&stride,&offset);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(ps.Get(),nullptr,0);
		ctx->VSSetConstantBuffers(0,1,&cb);ctx->PSSetConstantBuffers(0,1,&cb);
		ID3D11ShaderResourceView *srvs[]{palette_view.Get(),map_view.Get(),properties_view.Get(),shadow_active?shadow_srv.Get():nullptr};
		ctx->PSSetShaderResources(0,4,srvs);
		ID3D11SamplerState *ss=sampler.Get();ctx->PSSetSamplers(0,1,&ss);
		ctx->Draw(static_cast<UINT>(verts.size()),0);
		ctx->OMSetRenderTargets(0,nullptr,nullptr);
		const D3D11_BOX box{0,0,0,w,h,1};
		const auto readback_start=Clock::now();
		ctx->CopySubresourceRegion(staging.Get(),0,0,0,0,target.Get(),0,&box);
		if (FAILED(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped))) { ready=false;return false; }
		/* Copy only on a miss. Cached runs avoid command submission, shader
		 * execution and the GPU/CPU synchronization entirely. */
		static_assert(sizeof(Colour)==4);
		readback_ms+=std::chrono::duration<double,std::milli>(Clock::now()-readback_start).count();
		++readback_count;readback_pixels+=uint64_t(w)*h;
		const auto composite_start=Clock::now();
		Composite(dpi,x0,y0,w,h,mapped.pData,mapped.RowPitch);
		composite_ms+=std::chrono::duration<double,std::milli>(Clock::now()-composite_start).count();
		if(cacheable) {
			while(!cache.empty() && (cache.size()>=CACHE_ENTRIES || cache_bytes+estimated>CACHE_LIMIT)) {
				cache_bytes-=cache.front().Bytes();cache.erase(cache.begin());
			}
			CachedBatch entry{};
			entry.hash=hash;entry.shadow_id=shadow_id;entry.w=w;entry.h=h;entry.phase=phase;entry.colours=used_colours;entry.verts=normalized;
			entry.pixels.resize(size_t(w)*h);
			for(UINT y=0;y<h;++y) std::memcpy(entry.pixels.data()+size_t(y)*w,
				static_cast<const uint8_t *>(mapped.pData)+size_t(y)*mapped.RowPitch,size_t(w)*sizeof(Colour));
			cache_bytes+=entry.Bytes();cache.push_back(std::move(entry));
			ReportCache();
		}
		ctx->Unmap(staging.Get(),0);
		static const bool stats=std::getenv("OPENTTD_GPU_STATS")!=nullptr;
		if(stats && readback_count%120==0)Debug(Facility::Driver,Severity::Error,"Isometric GPU transfer totals: batches={} pixels={} upload_ms={:.2f} readback_wait_ms={:.2f} composite_ms={:.2f}",readback_count,readback_pixels,upload_ms,readback_ms,composite_ms);
		return true;
	}
};
MeshDevice &GetMeshDevice() { static MeshDevice device;return device; }
} // namespace

bool PrepareIsometricGpuShadows(std::span<const IsometricShadowVertex> triangles,IsometricGpuLight light)
{
	return GetMeshDevice().PrepareShadow(triangles,light);
}

bool DrawIsometricGpuBatch(std::span<const IsometricGpuVertex> vertices,const DrawPixelInfo &dpi,IsometricGpuLight light,int phase)
{
	return GetMeshDevice().Draw(vertices,dpi,light,phase);
}
#else
bool PrepareIsometricGpuShadows(std::span<const IsometricShadowVertex>,IsometricGpuLight) { return false; }
bool DrawIsometricGpuBatch(std::span<const IsometricGpuVertex>,const DrawPixelInfo &,IsometricGpuLight,int)
{
	return false;
}
#endif
