#pragma once
// SpriteAtlas.h — GPU Sprite Atlas System (Phase 2)
//
// Converts 8bpp ETRLE sprites and palettes to 32bpp RGBA textures,
// packs them into 2048x2048 (or 4096) GPU textures via bin-packing,
// and provides UV coordinates and offsets for instanced GPU rendering.

#include "Types.h"
#include "himage.h"
#include "vobject.h"
#include "SDL3/SDL.h"
#include <vector>
#include <unordered_map>

// Deferred transfer-buffer retirement.
//
// WHY: uploading a sprite used to do submit + SDL_WaitForGPUIdle + release, per
// VObject. Loading a sector registers hundreds of VObjects at once, and a GPU idle
// wait per VObject with VSYNC on looks exactly like a freeze. Worse, the transfer
// buffer was mapped with cycle=false, so the NEXT upload could overwrite pixels the
// GPU had not read yet.
//
// So: map with cycle=true (SDL rotates to a free region), park the buffer on a retire
// list instead of blocking, and flush the whole list with ONE wait per frame at a
// controlled point. Correctness is preserved, the stall is gone.
void AtlasDeferredRetire(SDL_GPUDevice* pDevice, SDL_GPUTransferBuffer* pXfer);

// Releases every retired buffer whose fence has signalled. Buffers still in
// flight are left for a later frame, so this does NOT block. Call once per frame.
void AtlasDeferredFlush(SDL_GPUDevice* pDevice);

// Ties every buffer queued since the last call to a fence taken from the command
// buffer that reads them, which is what lets AtlasDeferredFlush poll instead of
// stalling. Call right after submitting that command buffer. Passing nullptr is
// legal: those buffers simply fall back to being waited on.
void AtlasDeferredAttachFence(SDL_GPUFence* pFence);

// Number of buffers still parked, for diagnostics.
UINT32 AtlasDeferredPending();

enum class AtlasFormat : UINT8 { INDEXED = 0, DIRECT = 1, HD_RGBA = 2 };

struct AtlasSpriteDesc
{
	SDL_GPUTexture* pTexture;       // GPU Texture containing the sprite
	SDL_GPUTexture* pNormalTexture; // Paired normal map atlas page (DIRECT / HD_RGBA)
	float           u0, v0;         // Top-left UV in atlas
	float           u1, v1;     // Bottom-right UV in atlas
	INT16           sOffsetX;   // Original ETRLE offset X
	INT16           sOffsetY;   // Original ETRLE offset Y
	UINT16          usWidth;    // Sprite width in pixels
	UINT16          usHeight;   // Sprite height in pixels
	AtlasFormat     eFormat;    // How the pixel payload is encoded
};

// Unique key for a sprite: Video Object Handle (or ID) + sub-image index
struct SpriteKey
{
	UINT32 uiVObjectID;
	UINT16 usSubIndex;

	bool operator==(const SpriteKey& other) const
	{
		return uiVObjectID == other.uiVObjectID && usSubIndex == other.usSubIndex;
	}
};

struct SpriteKeyHash
{
	size_t operator()(const SpriteKey& k) const
	{
		return (size_t)k.uiVObjectID ^ ((size_t)k.usSubIndex << 16);
	}
};

class SpriteAtlasManager
{
public:
	static SpriteAtlasManager& Instance();

	// Initialize with active GPU device
	bool Init(SDL_GPUDevice* pDevice, UINT32 uiAtlasSize = 2048);

	// Free all GPU textures and cached atlas pages
	void Shutdown();

	// Unpack an 8bpp ETRLE subimage from HVOBJECT into an INDEXED pixel buffer
	// (width * height * 2 bytes). Emits 2 bytes per pixel where 0 is transparent
	// and 1..256 is the opaque palette index + 1.
	// Palette lookup happens on the GPU, so no palette is required here.
	static bool DecodeETRLEToIndexed(HVOBJECT hVObject, UINT16 usSubIndex, std::vector<UINT8>& outPixels);

	// Register a video object and upload all its sub-images into atlas pages
	bool RegisterVObject(UINT32 uiVObjectID, HVOBJECT hVObject, const SGPPaletteEntry* pPalette = nullptr);

	// Unregister a video object being destroyed. Removes it from m_HandleToID
	// and clears its sprite registry entries so a newly allocated HVOBJECT
	// at the same pointer address doesn't collide with stale descriptors.
	void UnregisterVObject(HVOBJECT hVObject);

	// Retrieve sprite descriptor (UVs, offsets, texture) for GPU rendering
	const AtlasSpriteDesc* GetSpriteDesc(UINT32 uiVObjectID, UINT16 usSubIndex);

	// Same, but looked up by HVOBJECT.
	//
	// The world renderer only ever holds an HVOBJECT: JA2's render path has no idea
	// what numeric VObject index a handle was created with, and the index is what the
	// atlas is keyed by. This reverse map is populated by RegisterVObject.
	// Returns false and leaves *ppDesc untouched when the handle or sub-image is
	// unknown (e.g. a 16bpp object, or a VObject created before this session).
	bool GetSpriteDescByHandle(HVOBJECT hVObject, UINT16 usSubIndex, const AtlasSpriteDesc** ppDesc);

	// Dump per-pool page counts, byte usage and registry size to the debug log.
	// Safe to call at any time; purely diagnostic.
	void LogStats(const char* pTag) const;

private:
	SpriteAtlasManager() = default;
	~SpriteAtlasManager() = default;

	bool                      m_bIsShutdown = false;

	struct PendingUpload
	{
		UINT32                    uiVObjectID;
		HVOBJECT                  hVObject;
		const SGPPaletteEntry*    pPalette;
	};
	std::vector<PendingUpload> m_PendingUploads;

	struct AtlasPage
	{
		SDL_GPUTexture* pTexture = nullptr;
		SDL_GPUTexture* pNormalTexture = nullptr;
		UINT32 uiWidth = 2048;
		UINT32 uiHeight = 2048;
		// Bin-packing state (skyline or shelf allocator)
		UINT32 uiCurrentX = 0;
		UINT32 uiCurrentY = 0;
		UINT32 uiMaxRowHeight = 0;
	};

	SDL_GPUDevice* m_pDevice = nullptr;
	UINT32 m_uiAtlasSize = 2048;
	std::vector<AtlasPage> m_IndexedPages;
	std::vector<AtlasPage> m_DirectPages;
	std::unordered_map<SpriteKey, AtlasSpriteDesc, SpriteKeyHash> m_SpriteRegistry;
	// HVOBJECT → uiVObjectID, so callers that only have a handle can still reach the atlas.
	std::unordered_map<HVOBJECT, UINT32> m_HandleToID;
	// Lowercase relative path under Data-HD/ -> full disk path for O(1) HD PNG override lookup.
	std::unordered_map<std::string, std::string> m_HdFiles;

	void ScanHDDirectory();
	bool FindHDSpritePath(const char* pImageFile, UINT16 usSubIndex, UINT16 usTotalCount, std::string& outDiskPath) const;
	bool FindHDNormalPath(const std::string& spriteDiskPath, std::string& outNormalPath) const;

	// Allocate a slot in the page pool matching eFormat, or create a new page there.
	// uiVObjectID is used for diagnostics only.
	bool AllocateSlot(AtlasFormat eFormat, UINT32 uiVObjectID, UINT16 usW, UINT16 usH, UINT32& outPageIndex, UINT32& outX, UINT32& outY);
};
