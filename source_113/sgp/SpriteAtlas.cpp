// SpriteAtlas.cpp — GPU Sprite Atlas System (Phase 2)
//
// Phase-2 Limitations (deferred to Phase 3/4):
// - ubShadeLevel/pShades[] shading is NOT baked into atlas tiles.
// - ppZStripInfo Z-gradients are NOT captured.
// - 16bpp objects use a dedicated raw-RGB565 upload path (no ETRLE decode).
#include "SpriteAtlas.h"
#include "DebugConsole.h"
#include <cstring>
#include <algorithm>
#include <cctype>
#include <filesystem>

// ──────────────────────────────────────────────────────────────────────────────
// Deferred transfer-buffer retirement
//
// Why this exists at all: SDL_ReleaseGPUTransferBuffer does NOT defer. The
// staging memory can go away while the GPU is still reading it, so a buffer
// cannot be released until the work that references it has completed.
//
// Why a fence rather than a wait: AtlasDeferredFlush used to call
// SDL_WaitForGPUIdle(), which stalls the CPU until EVERYTHING submitted so far
// has finished - including the frame just built. That is a full pipeline bubble
// on every frame in which any sprite was uploaded, for a release that almost
// always concerned work from an earlier frame.
//
// So each buffer is paired with the fence of the command buffer that will read
// it. A buffer is released only once its fence reports signalled, polled rather
// than waited on, so a buffer that is still in flight simply waits one more
// frame instead of stalling this one.
// ──────────────────────────────────────────────────────────────────────────────
struct AtlasRetiredXfer
{
	SDL_GPUTransferBuffer* pBuf;
	SDL_GPUFence*         pFence;      // null => no fence could be acquired for this buffer
	BOOLEAN               bOwnsFence;  // exactly one entry of a batch releases the fence handle
};

static std::vector<AtlasRetiredXfer> g_RetiredXfers;

// Refuses a buffer that is ALREADY waiting to be released, i.e. a genuine
// double-retire from two upload sites in the same batch.
//
// This guard deliberately looks ONLY at the pending set, never at a record of
// already-released handles. It used to consult a `g_ReleasedXfers` graveyard of
// pointers handed back to SDL, and that produced 30 bogus
// "refusing retire of ALREADY RELEASED ... (use-after-free)" warnings per run:
// SDL's allocator hands the same address straight back out for the NEXT
// SDL_CreateGPUTransferBuffer, so a brand-new buffer looked like a dead one.
// The warning was never catching a use-after-free, and worse, the refusal
// meant those buffers were never queued for release at all - a real leak, and
// the warning was mislabelled while blocking the very cleanup it claimed to
// protect. A raw pointer is not a stable identity, so it cannot be used this
// way. The duplicate-in-flight check is sound because those handles are still
// owned and unique.
void AtlasDeferredRetire(SDL_GPUDevice* pDevice, SDL_GPUTransferBuffer* pXfer)
{
	if (!pDevice || !pXfer)
		return;

	const bool bAlreadyPending = std::any_of(g_RetiredXfers.begin(), g_RetiredXfers.end(),
		[pXfer](const AtlasRetiredXfer& e) { return e.pBuf == pXfer; });

	if (bAlreadyPending)
	{
		DBGC(0, "[Atlas] refusing duplicate retire of transfer buffer %p (double release)", (void*)pXfer);
		return;
	}

	g_RetiredXfers.push_back({ pXfer, nullptr, FALSE });
}

// Releases whatever the GPU has finished with. Buffers still in flight are left
// for a later frame - that is the entire point, and it is why this no longer
// blocks the frame.
void AtlasDeferredFlush(SDL_GPUDevice* pDevice)
{
	if (!pDevice || g_RetiredXfers.empty())
		return;

	UINT32 uiReleased = 0;

	for (size_t i = g_RetiredXfers.size(); i > 0; --i)
	{
		const size_t idx = i - 1;
		AtlasRetiredXfer& e = g_RetiredXfers[idx];

		if (e.pFence)
		{
			// Query, do not wait: a buffer that is still in flight must NOT make
			// this frame block, it simply comes back on a later frame.
			if (!SDL_QueryGPUFence(pDevice, e.pFence))
				continue;

			// One fence handle can be referenced by every buffer of a batch, so
			// only its owner releases the handle. Releasing it twice would be a
			// use-after-free of the fence itself.
			if (e.bOwnsFence)
				SDL_ReleaseGPUFence(pDevice, e.pFence);
		}

		SDL_ReleaseGPUTransferBuffer(pDevice, e.pBuf);
		g_RetiredXfers.erase(g_RetiredXfers.begin() + (std::ptrdiff_t)idx);
		++uiReleased;
	}

	if (uiReleased)
	{
		DBGC(2, "[Atlas] retired %u transfer buffer(s), %u still in flight",
			 uiReleased, (UINT32)g_RetiredXfers.size());
	}
}

// Attaches a fence to every buffer queued since the last call, so the next
// flush can poll instead of stalling. Call this right after submitting the
// command buffer that reads those buffers.
void AtlasDeferredAttachFence(SDL_GPUFence* pFence)
{
	if (!pFence)
		return;

	BOOLEAN bFirst = TRUE;

	for (AtlasRetiredXfer& e : g_RetiredXfers)
	{
		if (e.pFence)
			continue;                   // already tracked by an earlier fence
		e.pFence    = pFence;
		e.bOwnsFence= bFirst;          // the batch shares one handle; one owner
		bFirst      = FALSE;
	}
}

UINT32 AtlasDeferredPending()
{
	return (UINT32)g_RetiredXfers.size();
}

SpriteAtlasManager& SpriteAtlasManager::Instance()
{
	// Static destruction order fiasco immunity: use leaky singleton pointer
	// so CRT atexit() will never destroy the manager and its STL maps while
	// SGPExit() / ShutdownStandardGamingPlatform() are still actively running.
	static SpriteAtlasManager* s_pInstance = new SpriteAtlasManager();
	return *s_pInstance;
}

bool SpriteAtlasManager::Init(SDL_GPUDevice* pDevice, UINT32 uiAtlasSize)
{
	m_bIsShutdown = false;
	if (!pDevice)
	{
		DBGC(0, "[Atlas] Init failed: invalid GPU device");
		return false;
	}

	// A previous Shutdown() drops every page texture but the VObjects themselves stay
	// alive and are never re-registered, so a device re-init would leave the atlas
	// permanently empty. Warn loudly instead of failing silently.
	if (!m_SpriteRegistry.empty())
	{
		DBGC(0, "[Atlas] WARNING: re-Init over a non-empty registry (%u sprites) — "
		           "those sprites must be re-registered or they will not render",
		     (UINT32)m_SpriteRegistry.size());
	}

	m_pDevice = pDevice;
	m_uiAtlasSize = uiAtlasSize;
	m_IndexedPages.clear();
	m_DirectPages.clear();
	m_SpriteRegistry.clear();
	m_HandleToID.clear();
	ScanHDDirectory();

	DBGC(0, "[Atlas] Initialized SpriteAtlasManager (page size: %ux%u, HD files: %u)", m_uiAtlasSize, m_uiAtlasSize, (UINT32)m_HdFiles.size());

	// Flush any registrations that arrived before the GPU device was ready.
	// NOTE: the queue stores raw HVOBJECT pointers, so it is only safe because every
	// VObject is loaded before the video/GPU subsystem comes up. Never let it grow
	// unbounded: that would mean something is registering VObjects from a live world.
	const size_t deferredCount = m_PendingUploads.size();
	if (deferredCount > 0)
	{
		DBGC(0, "[Atlas] Flushing %u deferred registrations", (UINT32)deferredCount);

		// Copy to avoid iterator invalidation (RegisterVObject does not push when m_pDevice != nullptr).
		std::vector<PendingUpload> pending = std::move(m_PendingUploads);
		m_PendingUploads.clear();

		UINT32 uiSucceeded = 0;
		UINT32 uiFailed = 0;
		for (auto& p : pending)
		{
			if (RegisterVObject(p.uiVObjectID, p.hVObject, p.pPalette))
				uiSucceeded++;
			else
				uiFailed++;
		}

		DBGC(0, "[Atlas] Deferred flush done: %u ok, %u failed", uiSucceeded, uiFailed);
	}

	LogStats("init");

	return true;
}

void SpriteAtlasManager::LogStats(const char* pTag) const
{
	const UINT32 uiPageBytes = m_uiAtlasSize * m_uiAtlasSize;
	const UINT32 uiIndexedBytes = (UINT32)m_IndexedPages.size() * uiPageBytes * 2u;
	const UINT32 uiDirectBytes = (UINT32)m_DirectPages.size() * uiPageBytes * 4u;

	DBGC(0, "[Atlas] %s: pools -> indexed %u pages (%u KB, R16), direct %u pages (%u KB, RGBA8); "
	           "%u sprites registered, %u deferred waiting",
	     pTag ? pTag : "stats",
	     (UINT32)m_IndexedPages.size(), uiIndexedBytes / 1024u,
	     (UINT32)m_DirectPages.size(), uiDirectBytes / 1024u,
	     (UINT32)m_SpriteRegistry.size(), (UINT32)m_PendingUploads.size());
}

void SpriteAtlasManager::Shutdown()
{
	m_bIsShutdown = true;
	if (m_pDevice)
	{
		for (auto& page : m_IndexedPages)
		{
			if (page.pTexture)
			{
				SDL_ReleaseGPUTexture(m_pDevice, page.pTexture);
				page.pTexture = nullptr;
			}
		}
		for (auto& page : m_DirectPages)
		{
			if (page.pTexture)
			{
				SDL_ReleaseGPUTexture(m_pDevice, page.pTexture);
				page.pTexture = nullptr;
			}
			if (page.pNormalTexture)
			{
				SDL_ReleaseGPUTexture(m_pDevice, page.pNormalTexture);
				page.pNormalTexture = nullptr;
			}
		}
	}

	m_IndexedPages.clear();
	m_DirectPages.clear();
	m_SpriteRegistry.clear();
	m_HandleToID.clear();
	m_PendingUploads.clear();
	m_pDevice = nullptr;
}

bool SpriteAtlasManager::DecodeETRLEToIndexed(HVOBJECT hVObject, UINT16 usSubIndex, std::vector<UINT8>& outPixels)
{
	if (!hVObject || !hVObject->pETRLEObject || !hVObject->pPixData)
		return false;

	if (usSubIndex >= hVObject->usNumberOfObjects)
		return false;

	const ETRLEObject* pObj = &hVObject->pETRLEObject[usSubIndex];
	UINT32 usWidth = (UINT32)pObj->usWidth;
	UINT32 usHeight = (UINT32)pObj->usHeight;

	if (usWidth == 0 || usHeight == 0)
	{
		outPixels.clear();
		return true; // Valid empty sprite (e.g. transparent spacer)
	}

	outPixels.assign((size_t)usWidth * usHeight * 2, 0);

	const UINT8* pSrc = static_cast<const UINT8*>(hVObject->pPixData) + pObj->uiDataOffset;
	const UINT8* pSrcEnd = pSrc + pObj->uiDataLength;

	for (UINT32 y = 0; y < usHeight; ++y)
	{
		UINT32 x = 0;
		for (;;)
		{
			if (pSrc >= pSrcEnd) { y = usHeight; break; }
			UINT8 ctl = *pSrc++;
			if (ctl == 0x00)
			{
				// End of line
				break;
			}
			else if (ctl & 0x80)
			{
				// Transparent run
				// 0 is the correct sentinel for transparency in R16_UNORM index format.
				// Buffer is already zero-filled.
				UINT32 run = (UINT32)(ctl & 0x7F);
				x += run;
			}
			else
			{
				// Non-transparent run of pixels (always keep reading until 0x00 EOL marker)
				UINT32 run = (UINT32)ctl;
				while (run-- > 0 && pSrc < pSrcEnd)
				{
					UINT8 palIdx = *pSrc++;
					if (x < usWidth)
					{
						UINT32 dstIdx = (y * usWidth + x) * 2;
						UINT16 val = (UINT16)palIdx + 1;
						outPixels[dstIdx + 0] = (UINT8)(val & 0xFF);
						outPixels[dstIdx + 1] = (UINT8)(val >> 8);
					}
					x++;
				}
			}
		}
	}

	return true;
}

bool SpriteAtlasManager::AllocateSlot(AtlasFormat eFormat, UINT32 uiVObjectID, UINT16 usW, UINT16 usH, UINT32& outPageIndex, UINT32& outX, UINT32& outY)
{
	// 1 pixel border padding to prevent texture bleeding during filtering
	const UINT32 pad = 1;
	UINT32 allocW = (UINT32)usW + pad * 2;
	UINT32 allocH = (UINT32)usH + pad * 2;

	if (allocW > m_uiAtlasSize || allocH > m_uiAtlasSize)
	{
		DBGC(0, "[Atlas] Sprite %ux%u exceeds atlas page size %u", usW, usH, m_uiAtlasSize);
		return false;
	}

	std::vector<AtlasPage>& pool = (eFormat == AtlasFormat::INDEXED) ? m_IndexedPages : m_DirectPages;

	// Simple Shelf / Next-Fit bin packer
	for (UINT32 i = 0; i < (UINT32)pool.size(); ++i)
	{
		AtlasPage& page = pool[i];
		if (page.uiCurrentX + allocW <= page.uiWidth)
		{
			if (page.uiCurrentY + allocH <= page.uiHeight)
			{
				outPageIndex = i;
				outX = page.uiCurrentX + pad;
				outY = page.uiCurrentY + pad;
				page.uiCurrentX += allocW;
				page.uiMaxRowHeight = std::max(page.uiMaxRowHeight, allocH);
				return true;
			}
		}
		else
		{
			// Advance to next row
			UINT32 nextY = page.uiCurrentY + page.uiMaxRowHeight;
			if (nextY + allocH <= page.uiHeight)
			{
				page.uiCurrentX = 0;
				page.uiCurrentY = nextY;
				page.uiMaxRowHeight = allocH;

				outPageIndex = i;
				outX = page.uiCurrentX + pad;
				outY = page.uiCurrentY + pad;
				page.uiCurrentX += allocW;
				return true;
			}
		}
	}

	// Create new page
	if (!m_pDevice)
		return false;

	SDL_GPUTextureCreateInfo tci = {};
	tci.type = SDL_GPU_TEXTURETYPE_2D;
	tci.format = (eFormat == AtlasFormat::INDEXED) ? SDL_GPU_TEXTUREFORMAT_R16_UNORM : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
	tci.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	tci.width = m_uiAtlasSize;
	tci.height = m_uiAtlasSize;
	tci.layer_count_or_depth = 1;
	tci.num_levels = 1;

	SDL_GPUTexture* pTex = SDL_CreateGPUTexture(m_pDevice, &tci);
	if (!pTex)
	{
		DBGC(0, "[Atlas] Failed to create GPU texture page: %s", SDL_GetError());
		return false;
	}

	UINT32 bpp = (eFormat == AtlasFormat::INDEXED) ? 2 : 4;
	UINT32 pageSize = m_uiAtlasSize * m_uiAtlasSize * bpp;
	
	SDL_GPUTransferBufferCreateInfo tbci = {};
	tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tbci.size = pageSize;
	
	SDL_GPUTransferBuffer* pClearTB = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
	if (pClearTB)
	{
		void* pMap = SDL_MapGPUTransferBuffer(m_pDevice, pClearTB, /*cycle=*/true);
		if (pMap)
		{
			memset(pMap, 0, pageSize);
			SDL_UnmapGPUTransferBuffer(m_pDevice, pClearTB);
		}
		
		SDL_GPUCommandBuffer* pCmd = SDL_AcquireGPUCommandBuffer(m_pDevice);
		if (pCmd)
		{
			SDL_GPUCopyPass* pCopy = SDL_BeginGPUCopyPass(pCmd);
			if (pCopy)
			{
				SDL_GPUTextureTransferInfo src = {};
				src.transfer_buffer = pClearTB;
				
				SDL_GPUTextureRegion dst = {};
				dst.texture = pTex;
				dst.w = m_uiAtlasSize;
				dst.h = m_uiAtlasSize;
				dst.d = 1;
				
				SDL_UploadToGPUTexture(pCopy, &src, &dst, false);
				SDL_EndGPUCopyPass(pCopy);
			}
			if (SDL_SubmitGPUCommandBuffer(pCmd))
			{
				AtlasDeferredRetire(m_pDevice, pClearTB);
			}
			else
			{
				SDL_ReleaseGPUTransferBuffer(m_pDevice, pClearTB);
			}
		}
	}

	SDL_GPUTexture* pNormalTex = nullptr;
	if (eFormat != AtlasFormat::INDEXED)
	{
		pNormalTex = SDL_CreateGPUTexture(m_pDevice, &tci);
		if (pNormalTex)
		{
			SDL_GPUTransferBuffer* pNormTB = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
			if (pNormTB)
			{
				void* pMap = SDL_MapGPUTransferBuffer(m_pDevice, pNormTB, /*cycle=*/true);
				if (pMap)
				{
					UINT32* p32 = (UINT32*)pMap;
					const UINT32 totalPx = m_uiAtlasSize * m_uiAtlasSize;
					for (UINT32 k = 0; k < totalPx; ++k) p32[k] = 0xFFFF8080u;
					SDL_UnmapGPUTransferBuffer(m_pDevice, pNormTB);
				}
				SDL_GPUCommandBuffer* pCmd = SDL_AcquireGPUCommandBuffer(m_pDevice);
				if (pCmd)
				{
					SDL_GPUCopyPass* pCopy = SDL_BeginGPUCopyPass(pCmd);
					if (pCopy)
					{
						SDL_GPUTextureTransferInfo src = {};
						src.transfer_buffer = pNormTB;
						SDL_GPUTextureRegion dst = {};
						dst.texture = pNormalTex;
						dst.w = m_uiAtlasSize;
						dst.h = m_uiAtlasSize;
						dst.d = 1;
						SDL_UploadToGPUTexture(pCopy, &src, &dst, false);
						SDL_EndGPUCopyPass(pCopy);
					}
					if (SDL_SubmitGPUCommandBuffer(pCmd)) AtlasDeferredRetire(m_pDevice, pNormTB);
					else SDL_ReleaseGPUTransferBuffer(m_pDevice, pNormTB);
				}
				else
				{
					SDL_ReleaseGPUTransferBuffer(m_pDevice, pNormTB);
				}
			}
		}
	}

	AtlasPage newPage;
	newPage.pTexture = pTex;
	newPage.pNormalTexture = pNormalTex;
	newPage.uiWidth = m_uiAtlasSize;
	newPage.uiHeight = m_uiAtlasSize;
	newPage.uiCurrentX = allocW;
	newPage.uiCurrentY = 0;
	newPage.uiMaxRowHeight = allocH;

	pool.push_back(newPage);
	outPageIndex = (UINT32)(pool.size() - 1);
	outX = pad;
	outY = pad;

	DBGC(2, "[Atlas] New %s page [%u] (%ux%u %s, %u KB) for VObj %u sprite %ux%u",
	     (eFormat == AtlasFormat::INDEXED) ? "indexed" : "direct",
	     outPageIndex, m_uiAtlasSize, m_uiAtlasSize,
	     (eFormat == AtlasFormat::INDEXED) ? "R16" : "RGBA8",
	     pageSize / 1024u, uiVObjectID, usW, usH);
	return true;
}

static std::string NormalizeHDPath(std::string s)
{
	for (char& c : s)
	{
		if (c == '\\') c = '/';
		else c = (char)std::tolower((unsigned char)c);
	}
	while (!s.empty() && (s.front() == '/' || s.front() == '.'))
	{
		if (s.rfind("./", 0) == 0) s.erase(0, 2);
		else if (s.front() == '/') s.erase(0, 1);
		else break;
	}
	return s;
}

void SpriteAtlasManager::ScanHDDirectory()
{
	m_HdFiles.clear();
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path hdRoot("Data-HD");
	if (!fs::exists(hdRoot, ec) || !fs::is_directory(hdRoot, ec))
		return;

	for (fs::recursive_directory_iterator it(hdRoot, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec))
	{
		if (ec) continue;
		if (!it->is_regular_file(ec)) continue;
		fs::path rel = fs::relative(it->path(), hdRoot, ec);
		if (ec) continue;
		std::string key = NormalizeHDPath(rel.generic_string());
		if (key.size() > 4 && key.compare(key.size() - 4, 4, ".png") == 0)
		{
			m_HdFiles[key] = it->path().string();
		}
	}
}

bool SpriteAtlasManager::FindHDSpritePath(const char* pImageFile, UINT16 usSubIndex, UINT16 usTotalCount, std::string& outDiskPath) const
{
	if (m_HdFiles.empty() || !pImageFile || !pImageFile[0])
		return false;

	std::string norm = NormalizeHDPath(pImageFile);
	size_t dot = norm.find_last_of('.');
	size_t slash = norm.find_last_of('/');
	if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
	{
		norm.erase(dot);
	}

	char idxBuf[16];
	snprintf(idxBuf, sizeof(idxBuf), "%u", (unsigned)usSubIndex);

	std::string candidates[3];
	candidates[0] = norm + "/" + idxBuf + ".png";
	candidates[1] = norm + "_" + idxBuf + ".png";
	const int count = (usTotalCount == 1) ? 3 : 2;
	if (usTotalCount == 1)
		candidates[2] = norm + ".png";

	for (int c = 0; c < count; ++c)
	{
		auto it = m_HdFiles.find(candidates[c]);
		if (it != m_HdFiles.end())
		{
			outDiskPath = it->second;
			return true;
		}
	}
	return false;
}

bool SpriteAtlasManager::FindHDNormalPath(const std::string& spriteDiskPath, std::string& outNormalPath) const
{
	if (m_HdFiles.empty() || spriteDiskPath.size() < 5)
		return false;

	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path rel = fs::relative(fs::path(spriteDiskPath), fs::path("Data-HD"), ec);
	if (ec) return false;
	std::string key = NormalizeHDPath(rel.generic_string());
	if (key.size() > 4 && key.compare(key.size() - 4, 4, ".png") == 0)
	{
		key.replace(key.size() - 4, 4, "_n.png");
		auto it = m_HdFiles.find(key);
		if (it != m_HdFiles.end())
		{
			outNormalPath = it->second;
			return true;
		}
	}
	return false;
}

static void GenerateSobelNormalMapRGBA8(const UINT8* pRGBA, UINT16 w, UINT16 h, int pitch, std::vector<UINT8>& outNorm)
{
	outNorm.resize((size_t)w * (size_t)h * 4u);
	auto sampleHeight = [&](int x, int y, float centerH) -> float {
		x = (x < 0) ? 0 : (x >= (int)w ? (int)w - 1 : x);
		y = (y < 0) ? 0 : (y >= (int)h ? (int)h - 1 : y);
		const UINT8* px = pRGBA + (size_t)y * pitch + (size_t)x * 4u;
		if (px[3] < 16) return centerH;
		return (0.299f * px[0] + 0.587f * px[1] + 0.114f * px[2]) * (1.0f / 255.0f);
	};

	const float strength = 2.6f;
	for (int y = 0; y < (int)h; ++y)
	{
		for (int x = 0; x < (int)w; ++x)
		{
			const UINT8* cp = pRGBA + (size_t)y * pitch + (size_t)x * 4u;
			UINT8* dst = outNorm.data() + ((size_t)y * w + (size_t)x) * 4u;
			if (cp[3] < 16)
			{
				dst[0] = 128; dst[1] = 128; dst[2] = 255; dst[3] = 255;
				continue;
			}
			float ch = (0.299f * cp[0] + 0.587f * cp[1] + 0.114f * cp[2]) * (1.0f / 255.0f);
			float tl = sampleHeight(x - 1, y - 1, ch), t = sampleHeight(x, y - 1, ch), tr = sampleHeight(x + 1, y - 1, ch);
			float l  = sampleHeight(x - 1, y,     ch),                                  r  = sampleHeight(x + 1, y,     ch);
			float bl = sampleHeight(x - 1, y + 1, ch), b = sampleHeight(x, y + 1, ch), br = sampleHeight(x + 1, y + 1, ch);

			float dX = (tr + 2.0f * r + br) - (tl + 2.0f * l + bl);
			float dY = (bl + 2.0f * b + br) - (tl + 2.0f * t + tr);
			float nx = -dX * strength;
			float ny = -dY * strength;
			float nz = 1.0f;
			float invLen = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
			nx *= invLen; ny *= invLen; nz *= invLen;

			dst[0] = (UINT8)std::clamp((int)(nx * 127.5f + 127.5f), 0, 255);
			dst[1] = (UINT8)std::clamp((int)(ny * 127.5f + 127.5f), 0, 255);
			dst[2] = (UINT8)std::clamp((int)(nz * 127.5f + 127.5f), 0, 255);
			dst[3] = 255;
		}
	}
}

bool SpriteAtlasManager::RegisterVObject(UINT32 uiVObjectID, HVOBJECT hVObject, const SGPPaletteEntry* pPalette)
{
	if (!hVObject)
		return false;

	// Record the handle → id mapping up front so it is populated on BOTH paths:
	// the deferred pre-init path and the live path. The world renderer only ever
	// has an HVOBJECT, so without this the atlas is unreachable from renderworld.
	m_HandleToID[hVObject] = uiVObjectID;


	if (m_pDevice == nullptr)
	{
		// Deferred: GPU not yet initialized (VObjects load before SDL_GPUDevice exists).
		// Hard bound: if the GPU never comes up, this vector would otherwise eat the heap
		// silently. 256k entries is far above any legitimate pre-init VObject count.
		static constexpr size_t kMaxDeferredUploads = 262144;
		if (m_PendingUploads.size() >= kMaxDeferredUploads)
		{
			DBGC(0, "[Atlas] Deferred queue overflow (%u entries) — dropping VObj %u",
			     (UINT32)m_PendingUploads.size(), uiVObjectID);
			return false;
		}
		m_PendingUploads.push_back({ uiVObjectID, hVObject, pPalette });
		return true;
	}
	if (hVObject->ubBitDepth == 16 && hVObject->p16BPPObject != nullptr && hVObject->usNumberOf16BPPObjects > 0)
	{
		/* 16bpp objects are already unpacked RGB565; skip ETRLE atlas packing for now, log via DBGC and return true (they will be handled by a future direct-RGB565 atlas path). */
		DBGC(2, "[Atlas] VObj %u is 16bpp (%u objs); ETRLE path skipped", uiVObjectID, hVObject->usNumberOf16BPPObjects);

		if (!m_pDevice)
			return false;

		// Self-contained batched upload for raw RGB565 subimages. Mirrors the
		// ETRLE path: one transfer buffer per subimage, ONE command buffer +
		// copy pass + submit + wait; transfer buffers freed on every exit path.
		struct P16Upload
		{
			SDL_GPUTransferBuffer* pXfer;
			SDL_GPUTexture*        pTexture;
			UINT16                 usWidth;
			UINT16                 usHeight;
			UINT32                 uiX;
			UINT32                 uiY;
		};
		std::vector<P16Upload> pending;
		pending.reserve(hVObject->usNumberOf16BPPObjects);

		std::vector<UINT8> rgba;
		bool fAllocationFailed = false;

		for (UINT16 i = 0; i < hVObject->usNumberOf16BPPObjects; ++i)
		{
			SpriteKey key = { uiVObjectID, i };
			if (m_SpriteRegistry.find(key) != m_SpriteRegistry.end())
				continue; // Already packed

			const SixteenBPPObjectInfo* pInfo = &hVObject->p16BPPObject[i];
			if (pInfo->p16BPPData == nullptr || pInfo->usWidth == 0 || pInfo->usHeight == 0)
			{
			AtlasSpriteDesc desc = {};
			desc.sOffsetX = pInfo->sOffsetX;
			desc.sOffsetY = pInfo->sOffsetY;
			desc.usWidth = 0;
			desc.usHeight = 0;
			desc.eFormat = AtlasFormat::DIRECT;
			m_SpriteRegistry[key] = desc;
			continue;
		}

		// Convert raw RGB565 -> RGBA8 row by row.
		// Raw RGB565 is intentional — matches the original game data which passes a NULL palette to vblitETRLE.
			const UINT32 w = (UINT32)pInfo->usWidth;
			const UINT32 h = (UINT32)pInfo->usHeight;
			rgba.assign((size_t)w * h * 4, 0);
			for (UINT32 y = 0; y < h; ++y)
			{
				const UINT16* srcRow = pInfo->p16BPPData + (size_t)y * w;
				UINT8* dstRow = rgba.data() + (size_t)y * w * 4;
				for (UINT32 x = 0; x < w; ++x)
				{
					UINT16 px = srcRow[x];
					dstRow[x * 4 + 0] = (UINT8)(((px >> 11) & 0x1F) * 255u / 31u);
					dstRow[x * 4 + 1] = (UINT8)(((px >>  5) & 0x3F) * 255u / 63u);
					dstRow[x * 4 + 2] = (UINT8)(( px        & 0x1F) * 255u / 31u);
					dstRow[x * 4 + 3] = 0xFFu;
				}
			}

			UINT32 pageIdx = 0, posX = 0, posY = 0;
			if (!AllocateSlot(AtlasFormat::DIRECT, uiVObjectID, pInfo->usWidth, pInfo->usHeight, pageIdx, posX, posY))
			{
				DBGC(0, "[Atlas] Failed to allocate atlas slot for 16bpp subimage %u (%ux%u)", i, pInfo->usWidth, pInfo->usHeight);
				fAllocationFailed = true;
				break;
			}

			AtlasPage& page = m_DirectPages[pageIdx];

			SDL_GPUTransferBufferCreateInfo tbci = {};
			tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
			tbci.size = (Uint32)rgba.size();

			SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
			if (!xfer)
			{
				DBGC(0, "[Atlas] SDL_CreateGPUTransferBuffer failed for 16bpp VObj %u subimage %u: %s", uiVObjectID, i, SDL_GetError());
				fAllocationFailed = true;
				break;
			}

			void* mapped = SDL_MapGPUTransferBuffer(m_pDevice, xfer, /*cycle=*/true);
			if (!mapped)
			{
				DBGC(0, "[Atlas] SDL_MapGPUTransferBuffer failed for 16bpp VObj %u subimage %u: %s", uiVObjectID, i, SDL_GetError());
				SDL_ReleaseGPUTransferBuffer(m_pDevice, xfer);
				fAllocationFailed = true;
				break;
			}
			memcpy(mapped, rgba.data(), rgba.size());
			SDL_UnmapGPUTransferBuffer(m_pDevice, xfer);

			P16Upload pu = {};
			pu.pXfer = xfer;
			pu.pTexture = page.pTexture;
			pu.usWidth = pInfo->usWidth;
			pu.usHeight = pInfo->usHeight;
			pu.uiX = posX;
			pu.uiY = posY;
			pending.push_back(pu);

			AtlasSpriteDesc desc = {};
			desc.pTexture = page.pTexture;
			desc.u0 = (float)posX / (float)page.uiWidth;
			desc.v0 = (float)posY / (float)page.uiHeight;
			desc.u1 = (float)(posX + pInfo->usWidth) / (float)page.uiWidth;
			desc.v1 = (float)(posY + pInfo->usHeight) / (float)page.uiHeight;
			desc.sOffsetX = pInfo->sOffsetX;
			desc.sOffsetY = pInfo->sOffsetY;
			desc.usWidth = pInfo->usWidth;
			desc.usHeight = pInfo->usHeight;
			desc.eFormat = AtlasFormat::DIRECT;

			m_SpriteRegistry[key] = desc;
		}

		if (fAllocationFailed)
		{
			// Release any transfer buffers staged before the failure to avoid leaks.
			for (auto& pu : pending)
				SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
			return false;
		}

		if (pending.empty())
			return true; // Nothing to upload: do not acquire a command buffer at all.

		SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_pDevice);
		if (!cmd)
		{
			DBGC(0, "[Atlas] SDL_AcquireGPUCommandBuffer failed for 16bpp VObj %u: %s", uiVObjectID, SDL_GetError());
			for (auto& pu : pending)
				SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
			return false;
		}

		SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
		if (!cp)
		{
			DBGC(0, "[Atlas] SDL_BeginGPUCopyPass failed for 16bpp VObj %u: %s", uiVObjectID, SDL_GetError());
			SDL_SubmitGPUCommandBuffer(cmd); // submit empty pass to release the command buffer
			for (auto& pu : pending)
				SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
			return false;
		}

		for (auto& pu : pending)
		{
			SDL_GPUTextureTransferInfo srcInfo = {};
			srcInfo.transfer_buffer = pu.pXfer;
			srcInfo.pixels_per_row = pu.usWidth;
			srcInfo.rows_per_layer = pu.usHeight;

			SDL_GPUTextureRegion dstRegion = {};
			dstRegion.texture = pu.pTexture;
			dstRegion.x = pu.uiX;
			dstRegion.y = pu.uiY;
			dstRegion.w = pu.usWidth;
			dstRegion.h = pu.usHeight;
			dstRegion.d = 1;

			SDL_UploadToGPUTexture(cp, &srcInfo, &dstRegion, false);
		}

		SDL_EndGPUCopyPass(cp);

		if (!SDL_SubmitGPUCommandBuffer(cmd))
		{
			DBGC(0, "[Atlas] SDL_SubmitGPUCommandBuffer failed for 16bpp VObj %u: %s", uiVObjectID, SDL_GetError());
			for (auto& pu : pending)
				SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
			return false;
		}

	// Park the staging buffers on the deferred list: ONE wait per frame in
	// AtlasDeferredFlush instead of one per VObject.
	for (auto& pu : pending)
		AtlasDeferredRetire(m_pDevice, pu.pXfer);

	return true;
	}

	if (!hVObject->pETRLEObject && hVObject->usNumberOfObjects > 0)
		return false;

	if (!m_pDevice)
		return false;

	if (hVObject->pETRLEObject && hVObject->usNumberOfObjects > 0)
		DBGC(2, "[Atlas] RegisterVObject ETRLE: VObj=%u objs=%u bitDepth=%u", uiVObjectID, (unsigned)hVObject->usNumberOfObjects, (unsigned)hVObject->ubBitDepth);

	// pPalette is intentionally unused in the indexed path: the atlas stores raw
	// 8bpp palette indices in R=G=B and resolves them on the GPU through the
	// per-instance palette page (see PLAN_GPU.md, Wave 1b). Kept in the public
	// signature because palette-page upload and 16bpp diagnostics need it.

	// Deferred upload batch: one transfer buffer per uploadable subimage, all
	// uploaded through a SINGLE command buffer + copy pass + submit + wait.
	struct PendingUpload
	{
		SDL_GPUTransferBuffer* pXfer;
		SDL_GPUTexture*        pTexture;
		UINT16                 usWidth;
		UINT16                 usHeight;
		UINT32                 uiX;
		UINT32                 uiY;
	};
	std::vector<PendingUpload> pending;
	pending.reserve(hVObject->usNumberOfObjects);

	bool fAllocationFailed = false;

	for (UINT16 i = 0; i < hVObject->usNumberOfObjects; ++i)
	{
		SpriteKey key = { uiVObjectID, i };
		if (m_SpriteRegistry.find(key) != m_SpriteRegistry.end())
			continue; // Already packed

		const ETRLEObject* pObj = &hVObject->pETRLEObject[i];
		if (pObj->usWidth == 0 || pObj->usHeight == 0)
		{
			AtlasSpriteDesc desc = {};
			desc.sOffsetX = pObj->sOffsetX;
			desc.sOffsetY = pObj->sOffsetY;
			desc.usWidth = 0;
			desc.usHeight = 0;
			desc.eFormat = AtlasFormat::INDEXED;
			m_SpriteRegistry[key] = desc;
			continue;
		}

		// Check Data-HD/ for a 32bpp RGBA PNG override; keeps logical world size & offset.
		std::string hdPath;
		if (FindHDSpritePath(hVObject->ImageFile, i, hVObject->usNumberOfObjects, hdPath))
		{
			SDL_Surface* pLoaded = SDL_LoadPNG(hdPath.c_str());
			if (pLoaded && pLoaded->w > 0 && pLoaded->h > 0 && pLoaded->w <= (int)m_uiAtlasSize && pLoaded->h <= (int)m_uiAtlasSize)
			{
				if (pLoaded->format != SDL_PIXELFORMAT_ABGR8888)
				{
					SDL_Surface* pConv = SDL_ConvertSurface(pLoaded, SDL_PIXELFORMAT_ABGR8888);
					SDL_DestroySurface(pLoaded);
					pLoaded = pConv;
				}
				if (pLoaded)
				{
					const UINT16 hdW = (UINT16)pLoaded->w;
					const UINT16 hdH = (UINT16)pLoaded->h;
					UINT32 hdPageIdx = 0, hdPosX = 0, hdPosY = 0;
					if (AllocateSlot(AtlasFormat::HD_RGBA, uiVObjectID, hdW, hdH, hdPageIdx, hdPosX, hdPosY))
					{
						AtlasPage& hdPage = m_DirectPages[hdPageIdx];
						const Uint32 byteSize = (Uint32)hdW * (Uint32)hdH * 4u;
						SDL_GPUTransferBufferCreateInfo tbci = {};
						tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
						tbci.size = byteSize;
						SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
						if (xfer)
						{
							void* mapped = SDL_MapGPUTransferBuffer(m_pDevice, xfer, /*cycle=*/true);
							if (mapped)
							{
								const int rowBytes = (int)hdW * 4;
								if (pLoaded->pitch == rowBytes)
								{
									memcpy(mapped, pLoaded->pixels, byteSize);
								}
								else
								{
									UINT8* dst = (UINT8*)mapped;
									const UINT8* src = (const UINT8*)pLoaded->pixels;
									for (UINT16 row = 0; row < hdH; ++row)
									{
										memcpy(dst + (size_t)row * rowBytes, src + (size_t)row * pLoaded->pitch, rowBytes);
									}
								}
								SDL_UnmapGPUTransferBuffer(m_pDevice, xfer);

								PendingUpload pu = {};
								pu.pXfer = xfer;
								pu.pTexture = hdPage.pTexture;
								pu.usWidth = hdW;
								pu.usHeight = hdH;
								pu.uiX = hdPosX;
								pu.uiY = hdPosY;
								pending.push_back(pu);

								AtlasSpriteDesc desc = {};
								desc.pTexture = hdPage.pTexture;
								desc.pNormalTexture = hdPage.pNormalTexture;
								desc.u0 = (float)hdPosX / (float)hdPage.uiWidth;
								desc.v0 = (float)hdPosY / (float)hdPage.uiHeight;
								desc.u1 = (float)(hdPosX + hdW) / (float)hdPage.uiWidth;
								desc.v1 = (float)(hdPosY + hdH) / (float)hdPage.uiHeight;
								desc.sOffsetX = pObj->sOffsetX;
								desc.sOffsetY = pObj->sOffsetY;
								desc.usWidth = pObj->usWidth;
								desc.usHeight = pObj->usHeight;
								desc.eFormat = AtlasFormat::HD_RGBA;
								m_SpriteRegistry[key] = desc;

								// Upload paired normal map (_n.png override or Sobel from RGBA)
								if (hdPage.pNormalTexture)
								{
									std::vector<UINT8> normBuf;
									bool hasCustomNorm = false;
									std::string normPath;
									if (FindHDNormalPath(hdPath, normPath))
									{
										SDL_Surface* pNormSurf = SDL_LoadPNG(normPath.c_str());
										if (pNormSurf && pNormSurf->w == (int)hdW && pNormSurf->h == (int)hdH)
										{
											if (pNormSurf->format != SDL_PIXELFORMAT_ABGR8888)
											{
												SDL_Surface* pNC = SDL_ConvertSurface(pNormSurf, SDL_PIXELFORMAT_ABGR8888);
												SDL_DestroySurface(pNormSurf);
												pNormSurf = pNC;
											}
											if (pNormSurf)
											{
												normBuf.resize(byteSize);
												const int rowBytes = (int)hdW * 4;
												for (UINT16 r = 0; r < hdH; ++r)
													memcpy(normBuf.data() + (size_t)r * rowBytes, (const UINT8*)pNormSurf->pixels + (size_t)r * pNormSurf->pitch, rowBytes);
												hasCustomNorm = true;
												SDL_DestroySurface(pNormSurf);
											}
										}
										else if (pNormSurf)
										{
											SDL_DestroySurface(pNormSurf);
										}
									}
									if (!hasCustomNorm)
									{
										GenerateSobelNormalMapRGBA8((const UINT8*)pLoaded->pixels, hdW, hdH, pLoaded->pitch, normBuf);
									}
									SDL_GPUTransferBuffer* nXfer = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
									if (nXfer)
									{
										void* nMap = SDL_MapGPUTransferBuffer(m_pDevice, nXfer, /*cycle=*/true);
										if (nMap)
										{
											memcpy(nMap, normBuf.data(), byteSize);
											SDL_UnmapGPUTransferBuffer(m_pDevice, nXfer);
											PendingUpload npu = {};
											npu.pXfer = nXfer;
											npu.pTexture = hdPage.pNormalTexture;
											npu.usWidth = hdW;
											npu.usHeight = hdH;
											npu.uiX = hdPosX;
											npu.uiY = hdPosY;
											pending.push_back(npu);
										}
										else
										{
											SDL_ReleaseGPUTransferBuffer(m_pDevice, nXfer);
										}
									}
								}

								SDL_DestroySurface(pLoaded);
								continue;
							}
							SDL_ReleaseGPUTransferBuffer(m_pDevice, xfer);
						}
					}
					SDL_DestroySurface(pLoaded);
				}
			}
			else if (pLoaded)
			{
				SDL_DestroySurface(pLoaded);
			}
		}

		std::vector<UINT8> rgba;
		if (!DecodeETRLEToIndexed(hVObject, i, rgba))
		{
			DBGC(0, "[Atlas] Failed to decode ETRLE subimage %u for VObj %u", i, uiVObjectID);
			continue;
		}

		UINT32 pageIdx = 0, posX = 0, posY = 0;
		if (!AllocateSlot(AtlasFormat::INDEXED, uiVObjectID, pObj->usWidth, pObj->usHeight, pageIdx, posX, posY))
		{
			DBGC(0, "[Atlas] Failed to allocate atlas slot for subimage %u (%ux%u)", i, pObj->usWidth, pObj->usHeight);
			continue;
		}

		AtlasPage& page = m_IndexedPages[pageIdx];

		// Stage pixel data in a transfer buffer; GPU submission is deferred until all subimages are staged.
		SDL_GPUTransferBufferCreateInfo tbci = {};
		tbci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tbci.size = (Uint32)rgba.size();

		SDL_GPUTransferBuffer* xfer = SDL_CreateGPUTransferBuffer(m_pDevice, &tbci);
		if (!xfer)
		{
			DBGC(0, "[Atlas] SDL_CreateGPUTransferBuffer failed for VObj %u subimage %u: %s", uiVObjectID, i, SDL_GetError());
			fAllocationFailed = true;
			break;
		}

		void* mapped = SDL_MapGPUTransferBuffer(m_pDevice, xfer, /*cycle=*/true);
		if (!mapped)
		{
			DBGC(0, "[Atlas] SDL_MapGPUTransferBuffer failed for VObj %u subimage %u: %s", uiVObjectID, i, SDL_GetError());
			SDL_ReleaseGPUTransferBuffer(m_pDevice, xfer);
			fAllocationFailed = true;
			break;
		}
		memcpy(mapped, rgba.data(), rgba.size());
		SDL_UnmapGPUTransferBuffer(m_pDevice, xfer);

		PendingUpload pu = {};
		pu.pXfer = xfer;
		pu.pTexture = page.pTexture;
		pu.usWidth = pObj->usWidth;
		pu.usHeight = pObj->usHeight;
		pu.uiX = posX;
		pu.uiY = posY;
		pending.push_back(pu);

		AtlasSpriteDesc desc = {};
		desc.pTexture = page.pTexture;
		desc.u0 = (float)posX / (float)page.uiWidth;
		desc.v0 = (float)posY / (float)page.uiHeight;
		desc.u1 = (float)(posX + pObj->usWidth) / (float)page.uiWidth;
		desc.v1 = (float)(posY + pObj->usHeight) / (float)page.uiHeight;
		desc.sOffsetX = pObj->sOffsetX;
		desc.sOffsetY = pObj->sOffsetY;
		desc.usWidth = pObj->usWidth;
		desc.usHeight = pObj->usHeight;
		desc.eFormat = AtlasFormat::INDEXED;

		m_SpriteRegistry[key] = desc;
	}

	if (fAllocationFailed)
	{
		// Release any transfer buffers staged before the failure to avoid leaks.
		for (auto& pu : pending)
			SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
		return false;
	}

	if (pending.empty())
		return true; // Nothing to upload: do not acquire a command buffer at all.

	SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(m_pDevice);
	if (!cmd)
	{
		DBGC(0, "[Atlas] SDL_AcquireGPUCommandBuffer failed for VObj %u: %s", uiVObjectID, SDL_GetError());
		for (auto& pu : pending)
			SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
		return false;
	}

	SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
	if (!cp)
	{
		DBGC(0, "[Atlas] SDL_BeginGPUCopyPass failed for VObj %u: %s", uiVObjectID, SDL_GetError());
		SDL_SubmitGPUCommandBuffer(cmd); // submit empty pass to release the command buffer
		for (auto& pu : pending)
			SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
		return false;
	}

	for (auto& pu : pending)
	{
		SDL_GPUTextureTransferInfo srcInfo = {};
		srcInfo.transfer_buffer = pu.pXfer;
		srcInfo.pixels_per_row = pu.usWidth;
		srcInfo.rows_per_layer = pu.usHeight;

		SDL_GPUTextureRegion dstRegion = {};
		dstRegion.texture = pu.pTexture;
		dstRegion.x = pu.uiX;
		dstRegion.y = pu.uiY;
		dstRegion.w = pu.usWidth;
		dstRegion.h = pu.usHeight;
		dstRegion.d = 1;

		SDL_UploadToGPUTexture(cp, &srcInfo, &dstRegion, false);
	}

	SDL_EndGPUCopyPass(cp);

	if (!SDL_SubmitGPUCommandBuffer(cmd))
	{
		DBGC(0, "[Atlas] SDL_SubmitGPUCommandBuffer failed for VObj %u: %s", uiVObjectID, SDL_GetError());
		for (auto& pu : pending)
			SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);
		return false;
	}

	// Park the staging buffers on the deferred list: ONE wait per frame in
	// AtlasDeferredFlush instead of one per VObject. That single change is what
	// stops a sector load (hundreds of VObjects) from looking like a freeze.
	for (auto& pu : pending)
		AtlasDeferredRetire(m_pDevice, pu.pXfer);

	return true;
}

const AtlasSpriteDesc* SpriteAtlasManager::GetSpriteDesc(UINT32 uiVObjectID, UINT16 usSubIndex)
{
	SpriteKey key = { uiVObjectID, usSubIndex };
	auto it = m_SpriteRegistry.find(key);
	if (it != m_SpriteRegistry.end())
		return &it->second;

	return nullptr;
}

bool SpriteAtlasManager::GetSpriteDescByHandle(HVOBJECT hVObject, UINT16 usSubIndex, const AtlasSpriteDesc** ppDesc)
{
	if (!hVObject || !ppDesc)
		return false;

	auto itID = m_HandleToID.find(hVObject);
	if (itID == m_HandleToID.end())
		return false;

	const AtlasSpriteDesc* pDesc = GetSpriteDesc(itID->second, usSubIndex);
	if (!pDesc)
		return false;

	*ppDesc = pDesc;
	return true;
}

void SpriteAtlasManager::UnregisterVObject(HVOBJECT hVObject)
{
	if (m_bIsShutdown || !hVObject)
		return;

	auto itID = m_HandleToID.find(hVObject);
	if (itID != m_HandleToID.end())
	{
		const UINT32 uiVObjectID = itID->second;
		m_HandleToID.erase(itID);

		for (UINT16 i = 0; i < hVObject->usNumberOfObjects; ++i)
		{
			SpriteKey key = { uiVObjectID, i };
			m_SpriteRegistry.erase(key);
		}

		if (hVObject->ubBitDepth == 16 && hVObject->p16BPPObject != nullptr)
		{
			for (UINT16 i = 0; i < hVObject->usNumberOf16BPPObjects; ++i)
			{
				SpriteKey key = { uiVObjectID, i };
				m_SpriteRegistry.erase(key);
			}
		}
	}
}
