#include "stdafx.h"
#include "../../xrCore/GWLogLimit.h"

#include <memory>
#include <DirectXTex.h>

using namespace DirectX;

#include "../../xrEngine/xr_ioc_cmd.h"

void fix_texture_name(LPSTR fn)
{
	auto _ext = strext(fn);
	if (_ext && (0 == _stricmp(_ext, ".tga") ||
		0 == _stricmp(_ext, ".dds") ||
		0 == _stricmp(_ext, ".bmp") ||
		0 == _stricmp(_ext, ".ogm")))
	{
		*_ext = 0;
	}
}

int get_texture_load_lod(const char* fn, size_t& w, size_t& h)
{
	static auto& target_size = CCC_Integer::FastCommand("render.experemental.target_res", 8192, 256, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
	auto min_size = (int)std::min(w, h);

	int target_lod = 0;

	while (min_size > target_size)
	{
		min_size /= 2;
		target_lod ++;
	}

	return std::max(target_lod, psTextureLOD);
}

u32 calc_texture_size(int lod, u32 mip_cnt, u32 orig_size)
{
	if (1 == mip_cnt)
	{
		return orig_size;
	}
	int _lod = lod;
	float res = float(orig_size);

	while (_lod > 0)
	{
		--_lod;
		res -= res / 1.333f;
	}
	return iFloor(res);
}

IC void	Reduce(size_t& w, size_t& h, size_t& l, int& skip)
{
	while ((l > 1) && (w > 4) && (h > 4) && skip)
	{
		w /= 2;
		h /= 2;
		l -= 1;

		skip--;
	}
	if (w < 4) w = 4;
	if (h < 4) h = 4;
}

// [GW compat] Background texture prefetch. A model that shows up during play (an NPC's weapon
// coming online) used to load its 4K textures on the main thread: 0.2-1 s hitches. The game
// names the models that are about to appear (GW_PrefetchVisual); a worker thread reads their
// .ogf, loads the textures (texture_load is already thread-safe: level load runs it in
// parallel) and keeps them until the main thread asks for them.
#include "../../xrEngine/IGame_Persistent.h"
#include "../../xrEngine/IGame_Level.h"
#include "../../xrEngine/device.h"
#include "../../xrEngine/Fmesh.h"
#include <thread>
#include <atomic>

namespace
{
	struct GWPrefetched { IRHISurface* Surface; u32 Size; };
	xrCriticalSection GWLock;
	xr_map<xr_string, GWPrefetched> GWReady;	// loaded, not asked for yet
	xr_set<xr_string> GWSeen;					// loaded or being loaded this level
	std::atomic<bool> GWStop{ false };
	std::atomic<bool> GWBusy{ false };
	std::atomic<u32> GWGeneration{ 0 };
	std::atomic<u64> GWBytes{ 0 };
	bool GWStarted = false;
	thread_local bool GWInWorker = false;
	constexpr u64 GWBudget = u64(1536) << 20;	// textures waiting to be used, at most

	xr_string GWKey(const char* Name)
	{
		string_path s; xr_strcpy(s, Name); fix_texture_name(s); _strlwr(s);
		return s;
	}

	void GWCollect(IReader* R, xr_vector<xr_string>& Out, int Depth)
	{
		if (Depth > 6) return;
		if (IReader* T = R->open_chunk(OGF_TEXTURE))
		{
			string_path Tex; T->r_stringZ(Tex, sizeof(Tex));
			for (int i = 0, n = _GetItemCount(Tex); i < n; ++i)
			{
				string_path One; _GetItem(Tex, i, One);
				if (One[0]) Out.push_back(One);
			}
			T->close();
		}
		if (IReader* C = R->open_chunk(OGF_CHILDREN))
		{
			for (u32 i = 0;; ++i)
			{
				IReader* O = C->open_chunk(i);
				if (!O) break;
				GWCollect(O, Out, Depth + 1);
				O->close();
			}
			C->close();
		}
	}

	void GWPrefetchTexture(const char* Name)
	{
		const xr_string Key = GWKey(Name);
		const u32 Gen = GWGeneration;
		{
			xrCriticalSectionGuard g(GWLock);
			if (!GWSeen.insert(Key).second) return;
		}
		if (GWBytes > GWBudget) return;
		string_path fn;
		if (!FS.exist(fn, _game_textures_, Key.c_str(), ".dds")) return;
		u32 Size = 0;
		GWInWorker = true;
		IRHISurface* S = RImplementation.texture_load(Key.c_str(), Size, false);
		GWInWorker = false;
		if (!S) return;
		xrCriticalSectionGuard g(GWLock);
		if (Gen != GWGeneration || GWReady.count(Key)) { _RELEASE(S); return; }
		GWReady[Key] = { S, Size };
		GWBytes += Size;
	}

	void GWPrefetchModel(const xr_string& Visual)
	{
		string_path fn;
		if (!FS.exist(fn, "$game_meshes$", Visual.c_str(), ".ogf")) return;
		IReader* R = FS.r_open(fn);
		if (!R) return;
		xr_vector<xr_string> Tex;
		GWCollect(R, Tex, 0);
		FS.r_close(R);
		for (const xr_string& T : Tex)
		{
			if (GWStop) return;
			GWPrefetchTexture(T.c_str());
			GWPrefetchTexture((T + "_bump").c_str());
			GWPrefetchTexture((T + "_bump#").c_str());
		}
	}

	// textures a model asked for during play: the CTexture shows a placeholder until the
	// worker has the real one, then GWAsyncApply() swaps it in on the main thread
	struct GWAsyncJob { ref_texture Texture; xr_string Key; IRHISurface* Placeholder; IRHISurface* Result; u32 Size; u32 Gen; };
	xr_list<GWAsyncJob> GWJobs;		// owned by the main thread, Key/Result shared under GWLock
	xr_deque<GWAsyncJob*> GWJobQueue;
	xr_vector<GWAsyncJob*> GWJobDone;
	IRHISurface* GWPlaceholder[3] = {};	// diffuse, _bump, _bump#

	bool GWRunAsyncJob()
	{
		GWAsyncJob* Job = nullptr;
		xr_string Key;
		{
			xrCriticalSectionGuard g(GWLock);
			if (GWJobQueue.empty()) return false;
			Job = GWJobQueue.front(); GWJobQueue.pop_front();
			Key = Job->Key;
		}
		u32 Size = 0;
		GWInWorker = true;
		IRHISurface* S = RImplementation.texture_load(Key.c_str(), Size, false);
		GWInWorker = false;
		xrCriticalSectionGuard g(GWLock);
		Job->Result = S; Job->Size = Size;
		GWJobDone.push_back(Job);
		return true;
	}

	void GWWorkerLoop()
	{
		xr_string Visual;
		while (!GWStop)
		{
			GWBusy = true;
			const bool Did = GWRunAsyncJob();
			GWBusy = false;
			if (Did) continue;
			if (!GW_PrefetchPop(Visual)) { Sleep(5); continue; }
			GWBusy = true;
			if (!GWStop) GWPrefetchModel(Visual);
			GWBusy = false;
		}
	}
}

// main thread: a texture the worker already has, or nullptr
static IRHISurface* GWTakePrefetched(const char* Name, u32& Size)
{
	if (GWInWorker) return nullptr;
	if (!GWStarted)
	{
		GWStarted = true;
		GWStop = false;
		std::thread(GWWorkerLoop).detach();
	}
	const xr_string Key = GWKey(Name);
	xrCriticalSectionGuard g(GWLock);
	GWSeen.insert(Key);
	auto it = GWReady.find(Key);
	if (it == GWReady.end()) return nullptr;
	IRHISurface* S = it->second.Surface;
	Size = it->second.Size;
	GWBytes -= Size;
	GWReady.erase(it);
	return S;
}

static IRHISurface* GWMakeGray()
{
	u32 Px[16]; for (u32& p : Px) p = 0xff808080;
	D3D11_TEXTURE2D_DESC D = {};
	D.Width = D.Height = 4; D.MipLevels = D.ArraySize = 1; D.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	D.SampleDesc.Count = 1; D.Usage = D3D11_USAGE_DEFAULT; D.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA Init = { Px, 16, 0 };
	ID3D11Texture2D* T = nullptr;
	if (FAILED(RDevice->CreateTexture2D(&D, &Init, &T)) || !T) return nullptr;
	RHITextureDesc desc;
	desc.Width = 4; desc.Height = 4; desc.Depth = 1; desc.MipLevels = 1;
	desc.Format = (ERHI_FORMAT)DXGI_FORMAT_R8G8B8A8_UNORM; desc.Usage = (ERHI_USAGE)D3D11_USAGE_DEFAULT;
	desc.BindFlags = (ERHI_BIND_FLAG)D3D11_BIND_SHADER_RESOURCE; desc.CPUAccessFlags = 0; desc.MiscFlags = 0;
	return GRHI->CreateTextureFromMemory(T, 0, desc);
}

// CTexture::Load during play: a big texture gets a placeholder now and the real one later.
// Returns true when it took the texture over.
static bool GWForceSync = false;
bool GWAsyncTexture(CTexture* T)
{
	if (GWForceSync || !ps_r__common_flags.test(RFLAG_GW_ASYNC_TEX) || !g_pGameLevel || load_screen_renderer.IsActive()) return false;
	const char* Name = *T->cName;
	if (!Name || strchr(Name, '$')) return false;
	const xr_string Key = GWKey(Name);
	// only world assets: a menu, a load screen or the PDA map must show at once, not after a placeholder
	for (const char* Pfx : { "ui\\", "intro\\", "map\\", "wm\\", "pda\\" })
		if (Key.find(Pfx) == 0) return false;
	string_path fn;
	if (FS.exist(fn, "$level$", Key.c_str(), ".dds")) return false;
	const CLocatorAPI::file* F = FS.exist(fn, _game_textures_, Key.c_str(), ".dds");
	if (!F || F->size_real < (1u << 20)) return false;
	{
		xrCriticalSectionGuard g(GWLock);
		if (GWReady.count(Key)) return false;	// prefetched: texture_load hands it over at once
	}
	const int Kind = strstr(Key.c_str(), "_bump#") ? 2 : strstr(Key.c_str(), "_bump") ? 1 : 0;
	if (!GWPlaceholder[Kind])
	{
		u32 Dummy = 0;
		GWInWorker = true;	// not from the prefetch cache
		GWPlaceholder[Kind] = Kind == 0 ? GWMakeGray() : RImplementation.texture_load(Kind == 1 ? "ed\\ed_dummy_bump" : "ed\\ed_dummy_bump#", Dummy, false);
		GWInWorker = false;
		if (!GWPlaceholder[Kind]) return false;
	}
	if (!GWStarted) { GWStarted = true; GWStop = false; std::thread(GWWorkerLoop).detach(); }
	T->surface_set(GWPlaceholder[Kind]);
	T->flags.MemoryUsage = 0;
	GWJobs.push_back({ T, Key, GWPlaceholder[Kind], nullptr, 0, GWGeneration });
	xrCriticalSectionGuard g(GWLock);
	GWJobQueue.push_back(&GWJobs.back());
	return true;
}

// main thread, every frame: swap finished textures in
void GWAsyncApply()
{
	xr_vector<GWAsyncJob*> Done;
	{
		xrCriticalSectionGuard g(GWLock);
		if (GWJobDone.empty()) return;
		Done.swap(GWJobDone);
	}
	for (GWAsyncJob* Job : Done)
	{
		CTexture* T = Job->Texture._get();
		if (Job->Result && T && T->pSurface == Job->Placeholder && Job->Gen == GWGeneration)
		{
			T->surface_set(Job->Result);
			T->flags.MemoryUsage = Job->Size;
		}
		_RELEASE(Job->Result);
		for (auto it = GWJobs.begin(); it != GWJobs.end(); ++it)
			if (&*it == Job) { GWJobs.erase(it); break; }
	}
}

// level unload: drop what wasn't used. Every job (and the texture reference it holds) must be gone before
// the level's resources are torn down: a job the worker was still loading used to outlive the level and drop
// its CTexture during the next load, while the resource manager was rebuilding (crash on a later save load)
void GWPrefetchClear()
{
	GW_PrefetchReset();
	{
		xrCriticalSectionGuard g(GWLock);
		++GWGeneration;
		GWJobQueue.clear();
	}
	for (int i = 0; i < 300 && GWBusy; ++i) Sleep(5);	// the job in the worker's hands, if any
	xr_vector<GWAsyncJob*> Done;
	{
		xrCriticalSectionGuard g(GWLock);
		Done.swap(GWJobDone);
		for (auto& it : GWReady) _RELEASE(it.second.Surface);
		GWReady.clear();
		GWSeen.clear();
		GWBytes = 0;
	}
	for (GWAsyncJob* Job : Done) _RELEASE(Job->Result);
	if (GWBusy)
	{
		Msg("! [GW] async texture worker still busy at level unload");
		return;
	}
	// a texture that outlives the level (still referenced) gets its real image now, synchronously
	xr_list<GWAsyncJob> Jobs;
	Jobs.swap(GWJobs);
	GWForceSync = true;
	for (GWAsyncJob& Job : Jobs)
	{
		CTexture* T = Job.Texture._get();
		if (T && T->pSurface == Job.Placeholder && !GWStop)
		{
			T->surface_set(nullptr);
			T->Load();
		}
	}
	GWForceSync = false;
	Jobs.clear();
}

// render shutdown: stop the worker before the device goes away
void GWPrefetchStop()
{
	GWStop = true;
	for (int i = 0; i < 200 && GWBusy; ++i) Sleep(10);
	GWPrefetchClear();
	GWStarted = false;
	GWAsyncApply();	// releases finished results (generation changed)
	for (IRHISurface*& P : GWPlaceholder) _RELEASE(P);
}

IC void PrintLoadTextureError(HRESULT hr, TexMetadata& imageInfo, const char* fname, int img_loaded_lod, D3D11_USAGE usage)
{
	auto isPowerOfTwo = [](int x)
		{
			return (x && !(x & (x - 1)));
		};

	const char* sizeIssue = (!isPowerOfTwo(imageInfo.height) || !isPowerOfTwo(imageInfo.width))
		? "Non-power-of-2 texture dimensions"
		: "Unknown creation error";

	string1024 errorDetails;
	xr_sprintf(errorDetails,
		"Failed to create 2D texture: %s\n"
		"                         Error: %s"
		"                         Error Code: (0x%08X)\n"
		"                         Dimensions: %dx%d\n"
		"                         Mip levels: %d (loaded LOD: %d)\n"
		"                         Format: %s\n"
		"                         Memory usage: %s\n"
		"                         Issue: %s",
		fname,
		Debug.dxerror2string(hr), hr,
		imageInfo.width,
		imageInfo.height,
		imageInfo.mipLevels,
		img_loaded_lod,
		magic_enum::enum_name(imageInfo.format).data(),
		(usage == D3D_USAGE_STAGING) ? "STAGING" : "DEFAULT",
		sizeIssue
	);

	//R_ASSERT3(false, errorDetails, "Texture creation failed");
	Msg("! TEXTURE CREATION ERROR: %s", errorDetails);
}

IRHISurface* CRender::load_texture(const char* fname, u32& msize, bool bStaging /* = false */)
{
	return this->texture_load(fname, msize, bStaging);
}

bool CRender::get_texture_metadata(const char* absolute_path, RHITextureMetadata* p_data)
{
	bool status = false;

	if (absolute_path == nullptr)
		return status;

	if (FS.exist(absolute_path)==nullptr)
		return status;

	IReader* pReader = FS.r_open(absolute_path);

	if (p_data == nullptr)
		return status;

	if (pReader == nullptr)
		return status;

	DirectX::TexMetadata metadata;
	HRESULT hr = DirectX::GetMetadataFromDDSMemory(pReader->pointer(), pReader->length(), DirectX::DDS_FLAGS::DDS_FLAGS_NONE, metadata);

	if (SUCCEEDED(hr))
	{
		p_data->width = metadata.width;
		p_data->height = metadata.height;
		p_data->format = metadata.format;
		p_data->mipmap_count = (u32)metadata.mipLevels;

		status = true;
	}

	if (pReader)
		pReader->close();

	return status;
}

IRHISurface* CRender::texture_load(const char* fRName, u32& ret_msize, bool bStaging)
{
	// Moved here just to avoid warning
	TexMetadata imageInfo{};

	// Staging control
	static bool bAllowStaging = !ps_r__common_flags.test(RFLAG_NO_RAM_TEXTURES);
	bStaging &= bAllowStaging;

	if (!bStaging)
	{
		u32 PrefetchedSize = 0;
		if (IRHISurface* S = GWTakePrefetched(fRName, PrefetchedSize))
		{
			ret_msize = PrefetchedSize;
			return S;
		}
	}

	DDS_FLAGS textureFlag = DDS_FLAGS::DDS_FLAGS_NONE;
	ID3DBaseTexture* pTexture2D = nullptr;
	ScratchImage scratchImage = {};
	string_path fn = {};
	u32 img_size = 0;
	int img_loaded_lod = 0;
	u32 mip_cnt = u32(-1);
	// validation
	R_ASSERT(fRName);
	R_ASSERT(fRName[0]);

	D3D11_USAGE usage = (bStaging) ? D3D_USAGE_STAGING : D3D_USAGE_DEFAULT;
	int bindFlags = (bStaging) ? 0 : D3D_BIND_SHADER_RESOURCE;
	int cpuAccessFlags = (bStaging) ? D3D_CPU_ACCESS_WRITE : 0;
	u32 miscFlags = imageInfo.miscFlags;

	// make file name
	string_path fname = {};
	xr_strcpy(fname, fRName);
	fix_texture_name(fname);
	IReader* reader = nullptr;
	if (!FS.exist(fn, _game_textures_, fname, ".dds") && strstr(fname, "_bump"))
	{
		goto _BUMP_from_base;
	}
	if (FS.exist(fn, "$level$", fname, ".dds"))
	{
		goto _DDS;
	}
	if (FS.exist(fn, "$game_saves$", fname, ".dds"))
	{
		goto _DDS;
	}
	if (FS.exist(fn, _game_textures_, fname, ".dds"))
	{
		goto _DDS;
	}

	Msg("! Can't find texture '%s'", fname);
	R_ASSERT(FS.exist(fn, _game_textures_, "ed\\ed_not_existing_texture", ".dds"));
	goto _DDS;

_DDS:
	{
		// Load and get header
		reader = FS.r_open(fn);
#ifdef DEBUG
		Msg("* Loaded: %s[%d]", fn, reader->length());
#endif // DEBUG
		img_size = reader->length();
		R_ASSERT(reader);
		HRESULT hr = GetMetadataFromDDSMemory(reader->pointer(), reader->length(), textureFlag, imageInfo);

		if (imageInfo.width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
			imageInfo.height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
		{
			string512 errMsg;
			xr_sprintf(errMsg, "Texture dimensions exceed hardware limits: %dx%d (Max: %d)",
				imageInfo.width, imageInfo.height,
				D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
			//R_ASSERT3(false, errMsg, fname);
		}

		if (FAILED(hr))
		{
			string1024 errorMsg;
			xr_sprintf(errorMsg, "Failed to get DDS metadata for '%s'\n"
				"File size: %u bytes\n"
				"Error: %s (0x%08X)\n"
				"Possible causes:\n"
				"- Corrupted DDS header\n"
				"- Unsupported DDS variant",
				fname, reader->length(),
				Debug.dxerror2string(hr), hr);

			VERIFY2(false, errorMsg);
			Msg("! DDS METADATA ERROR: %s", errorMsg);
			FS.r_close(reader);
			return nullptr;
		}

		{
			UINT flags = 0;
			UINT test_flags = D3D11_FORMAT_SUPPORT_SHADER_LOAD | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
			RDevice->CheckFormatSupport(imageInfo.format, &flags);

			if (test_flags != (flags & test_flags))
			{
				string512 errorMsg;
				xr_sprintf(errorMsg, "Unsupported texture format for '%s'\n"
					"                       Format: %s (%d)\n"
					"                       Required flags: 0x%08X\n"
					"                       Supported flags: 0x%08X\n"
					"                       Attempting fallback to 16BPP",
					fname,
					magic_enum::enum_name(imageInfo.format).data(),
					imageInfo.format,
					test_flags,
					flags);

				Msg("! TEXTURE FORMAT ERROR: %s", errorMsg);
				textureFlag = DDS_FLAGS::DDS_FLAGS_NO_16BPP;
				//R_ASSERT3(false, errorMsg, fname);
			}
		}

	}

	if (imageInfo.IsCubemap() || imageInfo.IsVolumemap())
	{
		goto _DDS_CUBE;
	}
	else
	{
		goto _DDS_2D;
	}
_DDS_CUBE:
	{
		HRESULT hr = LoadFromDDSMemory(reader->pointer(), reader->length(), textureFlag, &imageInfo, scratchImage);
		if (FAILED(hr))
		{
			const char* formatName = magic_enum::enum_name(imageInfo.format).data();
			string1024 errorMsg;
			xr_sprintf(errorMsg, sizeof(errorMsg),
				"Failed to load texture '%s'\n"
				"                         Error: %s"
				"                         Error Code: (0x%08X)\n"
				"                         Format: %s\n"
				"                         Dimensions: %dx%d\n"
				"                         Mip-levels: %d\n"
				"                         Suggested solutions:\n"
				"                         1. Check texture conversion settings\n"
				"                         2. Verify GPU format support\n"
				"                         3. Use DirectX TexTool for inspection",
				fname,
				Debug.dxerror2string(hr), hr, formatName,
				imageInfo.width, imageInfo.height,
				imageInfo.mipLevels);

			R_ASSERT3(false, errorMsg, "Texture loading failed");
			Msg("! TEXTURE ERROR: %s", errorMsg);

			return nullptr;
		}
		hr = CreateTextureEx(RDevice, scratchImage.GetImages(), scratchImage.GetImageCount(), imageInfo, usage,
			bindFlags, cpuAccessFlags, miscFlags, CREATETEX_FLAGS::CREATETEX_DEFAULT, &pTexture2D);
		scratchImage.Release();

		if (FAILED(hr) || pTexture2D == nullptr)
		{
			PrintLoadTextureError(hr, imageInfo, fname, img_loaded_lod, usage);
		}

		FS.r_close(reader);
		mip_cnt = static_cast<int>(imageInfo.mipLevels);
		ret_msize = calc_texture_size(img_loaded_lod, mip_cnt, img_size);

		// Create RHITextureDesc for the texture
		RHITextureDesc desc;
		desc.Width = imageInfo.width;
		desc.Height = imageInfo.height;
		desc.Depth = 1;
		desc.MipLevels = imageInfo.mipLevels;
		desc.Format = (ERHI_FORMAT)imageInfo.format;
		desc.Usage = (ERHI_USAGE)usage;
		desc.BindFlags = (ERHI_BIND_FLAG)bindFlags;
		desc.CPUAccessFlags = cpuAccessFlags;
		desc.MiscFlags = miscFlags;

		// Use GRHI to create the surface
		return GRHI->CreateTextureFromMemory(pTexture2D, 0, desc);
	}
_DDS_2D:
	{
		// Check for LMAP and compress if needed
		_strlwr(fn);

		img_loaded_lod = get_texture_load_lod(fn, imageInfo.width, imageInfo.height);

		HRESULT hr = LoadFromDDSMemory(reader->pointer(), reader->length(), textureFlag, &imageInfo, scratchImage);
		if (FAILED(hr))
		{
			const char* formatName = magic_enum::enum_name(imageInfo.format).data();
			string1024 errorMsg;
			xr_sprintf(errorMsg, sizeof(errorMsg),
				"Failed to load texture '%s'\n"
				"\t\t\t\tError: %s"
				"\t\t\t\tError Code: (0x%08X)\n"
				"\t\t\t\tFormat: %s\n"
				"\t\t\t\tDimensions: %dx%d\n"
				"\t\t\t\tMip-levels: %d\n"
				"\t\t\t\tSuggested solutions:\n"
				"\t\t\t\t1. Check texture conversion settings\n"
				"\t\t\t\t2. Verify GPU format support\n"
				"\t\t\t\t3. Use DirectX TexTool for inspection",
				fname,
				Debug.dxerror2string(hr), hr, formatName,
				imageInfo.width, imageInfo.height,
				imageInfo.mipLevels);

			R_ASSERT3(false, errorMsg, "Texture loading failed");
			Msg("! TEXTURE ERROR: %s", errorMsg);

			return nullptr;
		}
		int mip_lod = 0;
		if (img_loaded_lod)
		{
			const int oldMipmapCnt = imageInfo.mipLevels;
			Reduce(imageInfo.width, imageInfo.height, imageInfo.mipLevels, img_loaded_lod);
			mip_lod = oldMipmapCnt - imageInfo.mipLevels;
		}

		hr = CreateTextureEx(RDevice, scratchImage.GetImages() + mip_lod, scratchImage.GetImageCount() - mip_lod, imageInfo,
			usage, bindFlags, cpuAccessFlags, miscFlags, CREATETEX_FLAGS::CREATETEX_DEFAULT, &pTexture2D);

		// [GW compat] D3D11 refuses block-compressed textures whose size isn't a multiple
		// of 4 (e.g. GW's 839x421 BC2 loading screens): decompress them and retry
		if ((FAILED(hr) || pTexture2D == nullptr) && IsCompressed(imageInfo.format))
		{
			const DXGI_FORMAT Plain = IsSRGB(imageInfo.format) ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
			ScratchImage Decompressed;
			if (SUCCEEDED(Decompress(scratchImage.GetImages() + mip_lod, scratchImage.GetImageCount() - mip_lod, imageInfo, Plain, Decompressed)))
			{
				imageInfo = Decompressed.GetMetadata();
				hr = CreateTextureEx(RDevice, Decompressed.GetImages(), Decompressed.GetImageCount(), imageInfo,
					usage, bindFlags, cpuAccessFlags, miscFlags, CREATETEX_FLAGS::CREATETEX_DEFAULT, &pTexture2D);
				static std::atomic<u32> s_gw_cnt{0};
				if (SUCCEEDED(hr) && pTexture2D && GWLogAllow(s_gw_cnt, "unaligned compressed texture"))
					Msg("~ [GW compat] texture '%s' %ux%u is block-compressed with an unaligned size, loaded uncompressed", fname, (u32)imageInfo.width, (u32)imageInfo.height);
			}
		}

		FS.r_close(reader);
		scratchImage.Release();

		if (FAILED(hr) || pTexture2D == nullptr)
		{
			PrintLoadTextureError(hr, imageInfo, fname, img_loaded_lod, usage);
		}

		mip_cnt = static_cast<int>(imageInfo.mipLevels);
		ret_msize = calc_texture_size(img_loaded_lod, mip_cnt, img_size);

		// Create RHITextureDesc for the texture
		RHITextureDesc desc;
		desc.Width = imageInfo.width;
		desc.Height = imageInfo.height;
		desc.Depth = 1;
		desc.MipLevels = imageInfo.mipLevels;
		desc.Format = (ERHI_FORMAT)imageInfo.format;
		desc.Usage = (ERHI_USAGE)usage;
		desc.BindFlags = (ERHI_BIND_FLAG)bindFlags;
		desc.CPUAccessFlags = cpuAccessFlags;
		desc.MiscFlags = miscFlags;

		// Use GRHI to create the surface
		return GRHI->CreateTextureFromMemory(pTexture2D, 0, desc);
	}
_BUMP_from_base:
	{
		//Msg("! Fallback to default bump map: %s", fname);
		if (strstr(fname, "_bump#"))
		{
			R_ASSERT2(FS.exist(fn, _game_textures_, "ed\\ed_dummy_bump#", ".dds"), "ed_dummy_bump#");
			reader = FS.r_open(fn);
			R_ASSERT2(reader, fn);
			img_size = reader->length();
			goto _DDS_2D;
		}

		Msg("! Fallback to default bump map: %s", fname);
		if (strstr(fname, "_bump"))
		{
			R_ASSERT2(FS.exist(fn, _game_textures_, "ed\\ed_dummy_bump", ".dds"), "ed_dummy_bump");
			reader = FS.r_open(fn);
			R_ASSERT2(reader, fn);
			img_size = reader->length();
			goto _DDS_2D;
		}

		return nullptr;
	}
}
