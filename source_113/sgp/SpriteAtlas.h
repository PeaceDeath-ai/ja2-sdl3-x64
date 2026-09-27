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

struct AtlasSpriteDesc
{
	SDL_GPUTexture* pTexture;   // GPU Texture containing the sprite
	float           u0, v0;     // Top-left UV in atlas
	float           u1, v1;     // Bottom-right UV in atlas
	INT16           sOffsetX;   // Original ETRLE offset X
	INT16           sOffsetY;   // Original ETRLE offset Y
	UINT16          usWidth;    // Sprite width in pixels
	UINT16          usHeight;   // Sprite height in pixels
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

	// Unpack an ETRLE subimage from HVOBJECT directly into an RGBA8 pixel buffer (width * height * 4 bytes)
	// Returns false if sprite is empty or decompression fails.
	static bool DecodeETRLEToRGBA8(HVOBJECT hVObject, UINT16 usSubIndex, const SGPPaletteEntry* pPalette, std::vector<UINT8>& outPixels);

	// Register a video object and upload all its sub-images into atlas pages
	bool RegisterVObject(UINT32 uiVObjectID, HVOBJECT hVObject, const SGPPaletteEntry* pPalette = nullptr);

	// Retrieve sprite descriptor (UVs, offsets, texture) for GPU rendering
	const AtlasSpriteDesc* GetSpriteDesc(UINT32 uiVObjectID, UINT16 usSubIndex);

private:
	SpriteAtlasManager() = default;
	~SpriteAtlasManager() { Shutdown(); }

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
		UINT32 uiWidth = 2048;
		UINT32 uiHeight = 2048;
		// Bin-packing state (skyline or shelf allocator)
		UINT32 uiCurrentX = 0;
		UINT32 uiCurrentY = 0;
		UINT32 uiMaxRowHeight = 0;
	};

	SDL_GPUDevice* m_pDevice = nullptr;
	UINT32 m_uiAtlasSize = 2048;
	std::vector<AtlasPage> m_Pages;
	std::unordered_map<SpriteKey, AtlasSpriteDesc, SpriteKeyHash> m_SpriteRegistry;

	// Allocate a slot in an atlas page or create a new page
	bool AllocateSlot(UINT16 usW, UINT16 usH, UINT32& outPageIndex, UINT32& outX, UINT32& outY);
};
