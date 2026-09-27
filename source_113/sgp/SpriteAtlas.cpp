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

SpriteAtlasManager& SpriteAtlasManager::Instance()
{
	static SpriteAtlasManager s_Instance;
	return s_Instance;
}

bool SpriteAtlasManager::Init(SDL_GPUDevice* pDevice, UINT32 uiAtlasSize)
{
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
	m_Pages.clear();
	m_SpriteRegistry.clear();

	DBGC(0, "[Atlas] Initialized SpriteAtlasManager (page size: %ux%u)", m_uiAtlasSize, m_uiAtlasSize);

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

	DBGC(0, "[Atlas] Ready: %u pages, %u sprites, %u bytes/pixel budget per page",
	     (UINT32)m_Pages.size(), (UINT32)m_SpriteRegistry.size(), 4u);

	return true;
}

void SpriteAtlasManager::Shutdown()
{
	if (m_pDevice)
	{
		for (auto& page : m_Pages)
		{
			if (page.pTexture)
			{
				SDL_ReleaseGPUTexture(m_pDevice, page.pTexture);
				page.pTexture = nullptr;
			}
		}
	}

	m_Pages.clear();
	m_SpriteRegistry.clear();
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

	outPixels.assign(usWidth * usHeight * 4, 0);

	const UINT8* pSrc = static_cast<const UINT8*>(hVObject->pPixData) + pObj->uiDataOffset;
	const UINT8* pSrcEnd = pSrc + pObj->uiDataLength;

	for (UINT32 y = 0; y < usHeight; ++y)
	{
		UINT32 x = 0;
		while (x < usWidth)
		{
			if (pSrc >= pSrcEnd) { y = usHeight; break; }
			UINT8 ctl = *pSrc++;
			if (ctl & 0x80)
			{
				// Transparent run
				UINT32 run = (UINT32)(ctl & 0x7F);
				x += run;
			}
			else if (ctl == 0x00)
			{
				// End of line
				break;
			}
			else
			{
				// Non-transparent run of pixels
				UINT32 run = (UINT32)ctl;
				while (run-- > 0 && x < usWidth && pSrc < pSrcEnd)
				{
					UINT8 palIdx = *pSrc++;
					size_t dstIdx = (y * usWidth + x) * 4;
					outPixels[dstIdx + 0] = palIdx;
					outPixels[dstIdx + 1] = palIdx;
					outPixels[dstIdx + 2] = palIdx;
					outPixels[dstIdx + 3] = 0xFF; // Full opacity
					x++;
				}
			}
		}
	}

	return true;
}

bool SpriteAtlasManager::AllocateSlot(UINT16 usW, UINT16 usH, UINT32& outPageIndex, UINT32& outX, UINT32& outY)
{
	// 1 pixel border padding to prevent texture bleeding during filtering
	const UINT32 pad = 1;
	UINT32 allocW = usW + pad * 2;
	UINT32 allocH = usH + pad * 2;

	if (allocW > m_uiAtlasSize || allocH > m_uiAtlasSize)
	{
		DBGC(0, "[Atlas] Sprite %ux%u exceeds atlas page size %u", usW, usH, m_uiAtlasSize);
		return false;
	}

	// Simple Shelf / Next-Fit bin packer
	for (size_t i = 0; i < m_Pages.size(); ++i)
	{
		AtlasPage& page = m_Pages[i];
		if (page.uiCurrentX + allocW <= page.uiWidth)
		{
			if (page.uiCurrentY + allocH <= page.uiHeight)
			{
				outPageIndex = (UINT32)i;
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

				outPageIndex = (UINT32)i;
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
	tci.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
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

	AtlasPage newPage;
	newPage.pTexture = pTex;
	newPage.uiWidth = m_uiAtlasSize;
	newPage.uiHeight = m_uiAtlasSize;
	newPage.uiCurrentX = allocW;
	newPage.uiCurrentY = 0;
	newPage.uiMaxRowHeight = allocH;

	m_Pages.push_back(newPage);
	outPageIndex = (UINT32)(m_Pages.size() - 1);
	outX = pad;
	outY = pad;

	DBGC(0, "[Atlas] Allocated new GPU atlas page #%u (%ux%u)", outPageIndex, m_uiAtlasSize, m_uiAtlasSize);
	return true;
}

bool SpriteAtlasManager::RegisterVObject(UINT32 uiVObjectID, HVOBJECT hVObject, const SGPPaletteEntry* pPalette)
{
	if (!hVObject)
		return false;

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
		DBGC(0, "[Atlas] VObj %u is 16bpp (%u objs); ETRLE path skipped", uiVObjectID, hVObject->usNumberOf16BPPObjects);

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
			if (!AllocateSlot(pInfo->usWidth, pInfo->usHeight, pageIdx, posX, posY))
			{
				DBGC(0, "[Atlas] Failed to allocate atlas slot for 16bpp subimage %u (%ux%u)", i, pInfo->usWidth, pInfo->usHeight);
				fAllocationFailed = true;
				break;
			}

			AtlasPage& page = m_Pages[pageIdx];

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

			void* mapped = SDL_MapGPUTransferBuffer(m_pDevice, xfer, false);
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

		SDL_WaitForGPUIdle(m_pDevice);

		// Deferred release: all transfer buffers are freed after the single submit+wait.
		for (auto& pu : pending)
			SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);

		return true;
	}

	if (!hVObject->pETRLEObject && hVObject->usNumberOfObjects > 0)
		return false;

	if (!m_pDevice)
		return false;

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

		std::vector<UINT8> rgba;
		if (!DecodeETRLEToIndexed(hVObject, i, rgba))
		{
			DBGC(0, "[Atlas] Failed to decode ETRLE subimage %u for VObj %u", i, uiVObjectID);
			continue;
		}

		UINT32 pageIdx = 0, posX = 0, posY = 0;
		if (!AllocateSlot(pObj->usWidth, pObj->usHeight, pageIdx, posX, posY))
		{
			DBGC(0, "[Atlas] Failed to allocate atlas slot for subimage %u (%ux%u)", i, pObj->usWidth, pObj->usHeight);
			continue;
		}

		AtlasPage& page = m_Pages[pageIdx];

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

		void* mapped = SDL_MapGPUTransferBuffer(m_pDevice, xfer, false);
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

	SDL_WaitForGPUIdle(m_pDevice);

	// Deferred release: all transfer buffers are freed after the single submit+wait.
	for (auto& pu : pending)
		SDL_ReleaseGPUTransferBuffer(m_pDevice, pu.pXfer);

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
