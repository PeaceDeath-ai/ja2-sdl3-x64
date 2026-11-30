	#include "Cursor Control.h"

	#include "video.h"
	#include "SDL3/SDL.h"
	#include <string>
	#include <vector>
	#include <unordered_map>
	#include <cstring>
	#include <cctype>

#define HD_BUF_W (MAX_CURSOR_WIDTH * HD_CURSOR_SCALE)
#define HD_BUF_H (MAX_CURSOR_HEIGHT * HD_CURSOR_SCALE)

UINT32 g_MouseRGBABuffer[HD_BUF_W * HD_BUF_H] = {};
BOOLEAN g_MouseRGBAActive = FALSE;
static std::unordered_map<std::string, SDL_Surface*> s_HDCursorCache;
static UINT8 s_ubCursorTheme = CURSOR_THEME_OLED_CYAN;
static UINT32 s_LastRequestedCursorIndex = 0;
static BOOLEAN s_bHasLastRequestedCursor = FALSE;
static std::unordered_map<const CursorFileData*, std::pair<UINT8, UINT8>> s_OriginalCursorMeta;

static void ClearHDCursorBuffer(void)
{
	g_MouseRGBAActive = FALSE;
	memset(g_MouseRGBABuffer, 0, sizeof(g_MouseRGBABuffer));
}

static const char* GetCursorThemeFolder(UINT8 ubTheme)
{
	switch (ubTheme)
	{
	case CURSOR_THEME_OLED_CYAN:     return "oled_cyan";
	case CURSOR_THEME_NVG_GREEN:     return "nvg_green";
	case CURSOR_THEME_AMBER_PMC:     return "amber_pmc";
	case CURSOR_THEME_CRIMSON_VIPER: return "crimson_viper";
	default:                         return nullptr;
	}
}

static SDL_Surface* LoadPNGSurfaceFromVfsOrDisk(const std::string& relPath)
{
	SDL_Surface* pLoaded = nullptr;
	if (FileExists((STR)relPath.c_str()))
	{
		HWFILE hFile = FileOpen((STR)relPath.c_str(), FILE_ACCESS_READ);
		if (hFile != 0)
		{
			UINT32 uiSize = FileGetSize(hFile);
			if (uiSize > 0 && uiSize <= 16u * 1024u * 1024u)
			{
				std::vector<UINT8> buf(uiSize);
				UINT32 uiRead = 0;
				if (FileRead(hFile, buf.data(), uiSize, &uiRead) && uiRead == uiSize)
				{
					SDL_IOStream* pIO = SDL_IOFromConstMem(buf.data(), uiSize);
					if (pIO)
						pLoaded = SDL_LoadPNG_IO(pIO, true);
				}
			}
			FileClose(hFile);
		}
	}
	if (!pLoaded)
	{
		std::string diskPath = "Data-1.13/" + relPath;
		for (char& ch : diskPath)
		{
			if (ch == '\\') ch = '/';
		}
		pLoaded = SDL_LoadPNG(diskPath.c_str());
	}
	if (!pLoaded)
		return nullptr;

	if (pLoaded->format == SDL_PIXELFORMAT_RGBA32)
		return pLoaded;

	SDL_Surface* pRGBA = SDL_ConvertSurface(pLoaded, SDL_PIXELFORMAT_RGBA32);
	SDL_DestroySurface(pLoaded);
	return pRGBA;
}

static std::string BuildHDCursorStem(const UINT8* ubFilename)
{
	std::string stem;
	if (!ubFilename || !ubFilename[0])
		return stem;

	for (const UINT8* p = ubFilename; *p; ++p)
	{
		unsigned char c = *p;
		if (c == '\\' || c == '/')
			stem.push_back('_');
		else
			stem.push_back((char)std::tolower(c));
	}
	if (stem.size() >= 4 && stem.compare(stem.size() - 4, 4, ".sti") == 0)
		stem.resize(stem.size() - 4);
	return stem;
}

static SDL_Surface* GetHDCursorStripForTheme(const UINT8* ubFilename, UINT8 ubTheme)
{
	if (ubTheme == CURSOR_THEME_RETRO_1999)
		return nullptr;

	std::string stem = BuildHDCursorStem(ubFilename);
	if (stem.empty())
		return nullptr;

	const char* folder = GetCursorThemeFolder(ubTheme);
	std::string cacheKey = std::string(folder ? folder : "classic") + ":" + stem;
	auto it = s_HDCursorCache.find(cacheKey);
	if (it != s_HDCursorCache.end())
		return it->second;

	SDL_Surface* pRGBA = nullptr;
	if (folder != nullptr)
	{
		std::string themedPath = std::string("CURSORS_HD_THEMES\\") + folder + "\\" + stem + ".png";
		pRGBA = LoadPNGSurfaceFromVfsOrDisk(themedPath);
	}
	if (!pRGBA)
	{
		std::string basePath = "CURSORS_HD\\" + stem + ".png";
		pRGBA = LoadPNGSurfaceFromVfsOrDisk(basePath);
	}

	s_HDCursorCache[cacheKey] = pRGBA;
	return pRGBA;
}

static SDL_Surface* GetHDCursorStrip(const UINT8* ubFilename)
{
	return GetHDCursorStripForTheme(ubFilename, s_ubCursorTheme);
}

static bool BlitHDCursorLayer(const CursorFileData* pFileData, UINT16 usSubIndex,
                               INT32 dstLogicalX, INT32 dstLogicalY,
                               UINT16 srcLogicalW, UINT16 srcLogicalH)
{
	if (!pFileData || !pFileData->hVObject)
		return false;

	SDL_Surface* pStrip = GetHDCursorStrip(pFileData->ubFilename);
	if (!pStrip || !pStrip->pixels || pStrip->h <= 0)
		return false;

	UINT32 numFrames = (pFileData->hVObject->usNumberOfObjects > 0) ? pFileData->hVObject->usNumberOfObjects : 1;
	int cellW = pStrip->w / (int)numFrames;
	int cellH = pStrip->h;
	if ((pStrip->w % pStrip->h) == 0)
	{
		cellW = pStrip->h;
		numFrames = (UINT32)(pStrip->w / pStrip->h);
	}
	if (cellW <= 0 || cellH <= 0 || numFrames == 0)
		return false;

	UINT32 hdSubIndex = (UINT32)usSubIndex % numFrames;
	int copyW = (int)srcLogicalW * HD_CURSOR_SCALE;
	int copyH = (int)srcLogicalH * HD_CURSOR_SCALE;
	if (copyW > cellW) copyW = cellW;
	if (copyH > cellH) copyH = cellH;

	int srcBaseX = (int)hdSubIndex * cellW;
	int dstBaseX = dstLogicalX * HD_CURSOR_SCALE;
	int dstBaseY = dstLogicalY * HD_CURSOR_SCALE;

	const UINT8* pSrcBytes = (const UINT8*)pStrip->pixels;
	for (int sy = 0; sy < copyH; ++sy)
	{
		int dy = dstBaseY + sy;
		if (dy < 0 || dy >= HD_BUF_H) continue;
		const UINT32* pSrcRow = (const UINT32*)(pSrcBytes + (size_t)sy * pStrip->pitch) + srcBaseX;
		UINT32* pDstRow = g_MouseRGBABuffer + (size_t)dy * HD_BUF_W;

		for (int sx = 0; sx < copyW; ++sx)
		{
			int dx = dstBaseX + sx;
			if (dx < 0 || dx >= HD_BUF_W) continue;
			UINT32 s = pSrcRow[sx];
			UINT32 sa = (s >> 24) & 0xFFu;
			if (sa == 0u) continue;
			if (sa == 255u)
			{
				pDstRow[dx] = s;
				continue;
			}
			UINT32 d = pDstRow[dx];
			UINT32 da = (d >> 24) & 0xFFu;
			UINT32 inv = 255u - sa;
			UINT32 sr = s & 0xFFu, sg = (s >> 8) & 0xFFu, sb = (s >> 16) & 0xFFu;
			UINT32 dr = d & 0xFFu, dg = (d >> 8) & 0xFFu, db = (d >> 16) & 0xFFu;
			// Straight alpha compositing over buffer
			UINT32 outA = sa + (da * inv + 127u) / 255u;
			if (outA == 0u) continue;
			UINT32 r = (sr * sa + dr * ((da * inv + 127u) / 255u) + outA / 2u) / outA;
			UINT32 g = (sg * sa + dg * ((da * inv + 127u) / 255u) + outA / 2u) / outA;
			UINT32 b = (sb * sa + db * ((da * inv + 127u) / 255u) + outA / 2u) / outA;
			if (r > 255u) r = 255u;
			if (g > 255u) g = 255u;
			if (b > 255u) b = 255u;
			if (outA > 255u) outA = 255u;
			pDstRow[dx] = (outA << 24) | (b << 16) | (g << 8) | r;
		}
	}
	return true;
}


///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Cursor Database
//
///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN gfCursorDatabaseInit = FALSE;

CursorFileData *gpCursorFileDatabase;
CursorData		*gpCursorDatabase;
INT16					gsGlobalCursorYOffset = 0;
INT16					gsCurMouseOffsetX = 0;
INT16 				gsCurMouseOffsetY = 0;
UINT16				gsCurMouseHeight = 0;
UINT16				gsCurMouseWidth = 0;
UINT16				gusNumDataFiles = 0;
UINT32				guiExternVo;
UINT16				gusExternVoSubIndex;
UINT32				guiExtern2Vo;
UINT16				gusExtern2VoSubIndex;
UINT32				guiOldSetCursor = 0;
UINT32				guiDelayTimer = 0;


MOUSEBLT_HOOK				gMouseBltOverride = NULL;



BOOLEAN BltToMouseCursorFromVObject( HVOBJECT hVObject, UINT16 usVideoObjectSubIndex, UINT16 usXPos, UINT16 usYPos )
{
	BOOLEAN		ReturnValue;

	ReturnValue = BltVideoObject(MOUSE_BUFFER, hVObject, usVideoObjectSubIndex, usXPos, usYPos, VO_BLT_SRCTRANSPARENCY, NULL);

	return ReturnValue;
}

BOOLEAN BltToMouseCursorFromVObjectWithOutline( HVOBJECT hVObject, UINT16 usVideoObjectSubIndex, UINT16 usXPos, UINT16 usYPos )
{
	BOOLEAN		ReturnValue;
	ETRLEObject	*pTrav;
	INT16 sXPos, sYPos;

	// Adjust for offsets
	pTrav = &(hVObject->pETRLEObject[ usVideoObjectSubIndex ] );

	sXPos = 0;
	sYPos = 0;

	// Remove offsets...
	sXPos -= pTrav->sOffsetX;
	sYPos -= pTrav->sOffsetY;

	// Center!
	sXPos += ( ( gsCurMouseWidth - pTrav->usWidth ) / 2 );
	sYPos += ( ( gsCurMouseHeight - pTrav->usHeight ) / 2 );

	ReturnValue = BltVideoObjectOutline(MOUSE_BUFFER, hVObject, usVideoObjectSubIndex, sXPos, sYPos, Get16BPPColor( FROMRGB( 0, 255, 0 ) ), TRUE );

	return ReturnValue;
}


// THESE TWO PARAMETERS MUST POINT TO STATIC OR GLOBAL DATA, NOT AUTOMATIC VARIABLES
void InitCursorDatabase( CursorFileData *pCursorFileData, CursorData *pCursorData, UINT16 suNumDataFiles )
{
	// Set global values!

	gpCursorFileDatabase	= pCursorFileData;
	gpCursorDatabase			=	pCursorData;
	gusNumDataFiles				= suNumDataFiles;
	gfCursorDatabaseInit = TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Cursor Handlers
//
///////////////////////////////////////////////////////////////////////////////////////////////////

static bool IsHDIndexSelectedCursor(const UINT8* ubFilename)
{
	if (!ubFilename || !ubFilename[0])
		return true;
	std::string s = reinterpret_cast<const char*>(ubFilename);
	for (char& ch : s)
	{
		if (ch >= 'A' && ch <= 'Z')
			ch = (char)(ch - 'A' + 'a');
	}
	// Cursors whose uiSubIndex selects specific directional frames, aiming ring sizes, or static UI pointers
	static const char* const kIndexSelected[] = {
		"cursor.sti", "cur_exit.sti",
		"cur_tr.sti", "cur_trw.sti", "cur_try.sti",
		"cur_tr_ncth.sti", "cur_trw_ncth.sti", "cur_try_ncth.sti",
		"laptopcursor.sti", "fingercursor.sti", "ibeam.sti", "ibeamwhite.sti"
	};
	for (const char* name : kIndexSelected)
	{
		if (s.find(name) != std::string::npos)
			return true;
	}
	return false;
}

static void GetHDCursorLogicalSize(const CursorFileData* pFileData, const ETRLEObject* pTrav, UINT16* pW, UINT16* pH)
{
	if (pFileData && !(pFileData->ubFlags & USE_EXTERN_VO_CURSOR))
	{
		SDL_Surface* pStrip = GetHDCursorStrip(pFileData->ubFilename);
		if (pStrip && pStrip->h > 0 && (pStrip->w % pStrip->h) == 0)
		{
			UINT16 sz = (UINT16)(pStrip->h / HD_CURSOR_SCALE);
			if (sz > 0)
			{
				*pW = sz;
				*pH = sz;
				return;
			}
		}
	}
	*pW = pTrav ? pTrav->usWidth : 0;
	*pH = pTrav ? pTrav->usHeight : 0;
}

BOOLEAN LoadCursorData(UINT32 uiCursorIndex)
{
	// Load cursor data will load all data required for the cursor specified by this index
	CursorData		*pCurData;
	CursorImage		*pCurImage;
	UINT32				cnt;
	INT16					sMaxHeight = -1;
	INT16					sMaxWidth = -1;
	ETRLEObject *pTrav;

	pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

	for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
	{

		pCurImage = &( pCurData->Composites[ cnt ] );

		if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].fLoaded == FALSE )
		{
			//
			// The file containing the video object hasn't been loaded yet. Let's load it now
			//
			VOBJECT_DESC VideoObjectDescription;
			// FIRST LOAD AS AN HIMAGE SO WE CAN GET AUX DATA!
			HIMAGE				hImage;
			AuxObjectData *pAuxData;


			// ATE: First check if we are using an extern vo cursor...
			if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR )
			{
				// Let's check if we have NOT NULL here...
				if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject == NULL )
				{
					// Something wrong here...

				}

			}
			else
			{
				hImage = CreateImage( (CHAR8 *)gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFilename, IMAGE_ALLDATA );
				if (hImage == NULL)
				{
					return( FALSE );
				}

				VideoObjectDescription.fCreateFlags = VOBJECT_CREATE_FROMHIMAGE;
				VideoObjectDescription.hImage				= hImage;

				if ( !AddVideoObject( &VideoObjectDescription, &( gpCursorFileDatabase[ pCurImage->uiFileIndex ].uiIndex) ) )
				{
					return( FALSE );
				}

				// Check for animated tile
				if (hImage->uiAppDataSize > 0 )
				{
					// Valid auxiliary data, so get # od frames from data
					pAuxData = ( AuxObjectData* ) hImage->pAppData;

					if ( pAuxData->fFlags & AUX_ANIMATED_TILE )
					{
						gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags |= ANIMATED_CURSOR;
						gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubNumberOfFrames = pAuxData->ubNumberOfFrames;
					}
				}

				// the hImage is no longer needed
				DestroyImage( hImage );

				// Save hVObject....
				GetVideoObject( &(gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject), gpCursorFileDatabase[ pCurImage->uiFileIndex ].uiIndex );

			}

			gpCursorFileDatabase[ pCurImage->uiFileIndex ].fLoaded = TRUE;

			if (s_OriginalCursorMeta.find(&gpCursorFileDatabase[pCurImage->uiFileIndex]) == s_OriginalCursorMeta.end())
			{
				s_OriginalCursorMeta[&gpCursorFileDatabase[pCurImage->uiFileIndex]] = std::make_pair(
					gpCursorFileDatabase[pCurImage->uiFileIndex].ubFlags,
					gpCursorFileDatabase[pCurImage->uiFileIndex].ubNumberOfFrames);
			}

			if ( !( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR ) &&
			     !IsHDIndexSelectedCursor( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFilename ) )
			{
				SDL_Surface* pStrip = GetHDCursorStrip( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFilename );
				if ( pStrip && pStrip->h > 0 && (pStrip->w % pStrip->h) == 0 )
				{
					int hdFrames = pStrip->w / pStrip->h;
					if ( hdFrames > 1 && hdFrames <= 255 )
					{
						gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags |= ANIMATED_CURSOR;
						gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubNumberOfFrames = (UINT8)hdFrames;
					}
				}
			}

		}

		// Get ETRLE Data for this video object
		pTrav = &(gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject->pETRLEObject[ pCurImage->uiSubIndex ] );

		if( !pTrav )
		{
			return FALSE;
		}

		UINT16 layerW = 0, layerH = 0;
		GetHDCursorLogicalSize( &gpCursorFileDatabase[ pCurImage->uiFileIndex ], pTrav, &layerW, &layerH );

		if ( layerH > sMaxHeight	)
		{
			sMaxHeight = layerH;
		}

		if ( layerW	> sMaxWidth )
		{
			sMaxWidth = layerW;
		}

	}


	pCurData->usHeight = sMaxHeight;
	pCurData->usWidth = sMaxWidth;


	if ( pCurData->sOffsetX == CENTER_CURSOR )
	{
		pCurData->sOffsetX = ( pCurData->usWidth / 2 );
	}
	if ( pCurData->sOffsetX == RIGHT_CURSOR )
	{
		pCurData->sOffsetX = pCurData->usWidth;
	}
	if ( pCurData->sOffsetX == LEFT_CURSOR )
	{
		pCurData->sOffsetX = 0;
	}

	if ( pCurData->sOffsetY == CENTER_CURSOR )
	{
		pCurData->sOffsetY = ( pCurData->usHeight / 2 );
	}
	if ( pCurData->sOffsetY == BOTTOM_CURSOR )
	{
		pCurData->sOffsetY = pCurData->usHeight;
	}
	if ( pCurData->sOffsetY == TOP_CURSOR )
	{
		pCurData->sOffsetY = 0;
	}


	gsCurMouseOffsetX	= pCurData->sOffsetX;
	gsCurMouseOffsetY	= pCurData->sOffsetY;
	gsCurMouseHeight	= pCurData->usHeight;
	gsCurMouseWidth		= pCurData->usWidth;

	// Adjust relative offsets
	for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
	{
		pCurImage = &( pCurData->Composites[ cnt ] );

		// Get ETRLE Data for this video object
		pTrav = &(gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject->pETRLEObject[ pCurImage->uiSubIndex ] );

		if( !pTrav )
		{
			return FALSE;
		}

		UINT16 layerW = 0, layerH = 0;
		GetHDCursorLogicalSize( &gpCursorFileDatabase[ pCurImage->uiFileIndex ], pTrav, &layerW, &layerH );

		if ( pCurImage->usPosX == CENTER_SUBCURSOR )
		{
			pCurImage->usPosX = pCurData->sOffsetX - ( layerW / 2 );
		}

		if ( pCurImage->usPosY == CENTER_SUBCURSOR )
		{
			pCurImage->usPosY = pCurData->sOffsetY - ( layerH / 2 );
		}

	}


	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void UnLoadCursorData(UINT32 uiCursorIndex)
{
	// This function will unload add data used for this cursor
	//
	// Ok, first we make sure that the video object file is indeed loaded. Once this is verified, we will
	// move on to the deletion
	//
	CursorData		*pCurData;
	CursorImage		*pCurImage;
	UINT32				cnt;

	pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

	for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
	{

		pCurImage = &( pCurData->Composites[ cnt ] );

		if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].fLoaded )
		{
			if ( !( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR ) )
			{
				DeleteVideoObjectFromIndex( gpCursorFileDatabase[ pCurImage->uiFileIndex ].uiIndex);
				gpCursorFileDatabase[ pCurImage->uiFileIndex ].uiIndex = 0;
			}
			gpCursorFileDatabase[ pCurImage->uiFileIndex ].fLoaded = FALSE;
		}

	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////

void	CursorDatabaseClear(void)
{
	UINT32	uiIndex;

	for (uiIndex = 0; uiIndex < gusNumDataFiles; uiIndex++)
	{
	if (gpCursorFileDatabase[uiIndex].fLoaded == TRUE)
	{
			if ( !( gpCursorFileDatabase[ uiIndex ].ubFlags & USE_EXTERN_VO_CURSOR ) )
			{
		DeleteVideoObjectFromIndex( gpCursorFileDatabase[uiIndex].uiIndex);
				gpCursorFileDatabase[uiIndex].uiIndex = 0;
			}

		gpCursorFileDatabase[uiIndex].fLoaded = FALSE;
	}
	}

	for (auto& kv : s_HDCursorCache)
	{
		if (kv.second)
			SDL_DestroySurface(kv.second);
	}
	s_HDCursorCache.clear();
	s_OriginalCursorMeta.clear();
	ClearHDCursorBuffer();
}

UINT8 GetCursorTheme( void )
{
	return s_ubCursorTheme;
}

void RefreshActiveCursorTheme( void )
{
	if ( gfCursorDatabaseInit && s_bHasLastRequestedCursor )
	{
		SetCurrentCursorFromDatabase( s_LastRequestedCursorIndex );
	}
}

void SetCursorTheme( UINT8 ubTheme )
{
	if ( ubTheme >= NUM_CURSOR_THEMES )
	{
		ubTheme = CURSOR_THEME_CLASSIC_HD;
	}
	if ( s_ubCursorTheme == ubTheme )
	{
		return;
	}
	s_ubCursorTheme = ubTheme;

	for (auto& kv : s_HDCursorCache)
	{
		if (kv.second)
			SDL_DestroySurface(kv.second);
	}
	s_HDCursorCache.clear();

	if ( gpCursorFileDatabase != NULL )
	{
		for (UINT32 uiIndex = 0; uiIndex < gusNumDataFiles; uiIndex++)
		{
			CursorFileData* pFile = &gpCursorFileDatabase[uiIndex];
			if (!pFile->fLoaded)
				continue;

			auto metaIt = s_OriginalCursorMeta.find(pFile);
			if (metaIt != s_OriginalCursorMeta.end())
			{
				pFile->ubFlags = metaIt->second.first;
				pFile->ubNumberOfFrames = metaIt->second.second;
			}

			if ( !(pFile->ubFlags & USE_EXTERN_VO_CURSOR) && !IsHDIndexSelectedCursor(pFile->ubFilename) )
			{
				SDL_Surface* pStrip = GetHDCursorStrip(pFile->ubFilename);
				if ( pStrip && pStrip->h > 0 && (pStrip->w % pStrip->h) == 0 )
				{
					int hdFrames = pStrip->w / pStrip->h;
					if ( hdFrames > 1 && hdFrames <= 255 )
					{
						pFile->ubFlags |= ANIMATED_CURSOR;
						pFile->ubNumberOfFrames = (UINT8)hdFrames;
					}
				}
			}
		}
	}

	RefreshActiveCursorTheme();
}

static void BlitPreviewCell565( UINT16* pDestBuf, UINT32 destPitchWords, INT32 dstX, INT32 dstY, INT32 dstW, INT32 dstH,
                                const SDL_Surface* pStrip, INT32 cellIndex, bool nearestPixel )
{
	if ( !pDestBuf || !pStrip || !pStrip->pixels || pStrip->h <= 0 )
		return;

	const int cellSize = pStrip->h;
	const int numCells = max( 1, pStrip->w / cellSize );
	const int cell = (cellIndex >= 0 && cellIndex < numCells) ? cellIndex : 0;
	const int srcX0 = cell * cellSize;
	const UINT8* pSrcBytes = (const UINT8*)pStrip->pixels;

	for ( INT32 y = 0; y < dstH; ++y )
	{
		const INT32 dy = dstY + y;
		if ( dy < 0 || dy >= (INT32)SCREEN_HEIGHT ) continue;
		const INT32 sy = (INT32)((y * cellSize) / max(1, dstH));
		const INT32 qy = nearestPixel ? ((sy / 2) * 2) : sy;
		const UINT32* pSrcRow = (const UINT32*)(pSrcBytes + (size_t)qy * pStrip->pitch) + srcX0;
		UINT16* pDstRow = pDestBuf + (size_t)dy * destPitchWords;

		for ( INT32 x = 0; x < dstW; ++x )
		{
			const INT32 dx = dstX + x;
			if ( dx < 0 || dx >= (INT32)SCREEN_WIDTH ) continue;
			const INT32 sx = (INT32)((x * cellSize) / max(1, dstW));
			const INT32 qx = nearestPixel ? ((sx / 2) * 2) : sx;
			const UINT32 s = pSrcRow[ qx ];
			const UINT32 a = (s >> 24) & 0xFFu;
			if ( a < 105u )
				continue;

			const UINT32 sr = s & 0xFFu;
			const UINT32 sg = (s >> 8) & 0xFFu;
			const UINT32 sb = (s >> 16) & 0xFFu;
			// Composite against dark OLED glass card base (#0E1420) so pixels stay non-0x0021 cleanly
			const UINT32 r = (sr * a + 14u * (255u - a) + 127u) / 255u;
			const UINT32 g = (sg * a + 20u * (255u - a) + 127u) / 255u;
			const UINT32 b = (sb * a + 32u * (255u - a) + 127u) / 255u;
			UINT16 col565 = (UINT16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
			if ( col565 == 0x0021 ) col565 = 0x0020;
			pDstRow[ dx ] = col565;
		}
	}
}

BOOLEAN BlitCursorThemePreviewToBuffer( UINT32 uiDestBuffer, UINT8 ubTheme, INT32 dstX, INT32 dstY )
{
	if ( ubTheme >= NUM_CURSOR_THEMES )
		return FALSE;

	const bool isRetro = (ubTheme == CURSOR_THEME_RETRO_1999);
	const UINT8 srcTheme = isRetro ? (UINT8)CURSOR_THEME_CLASSIC_HD : ubTheme;
	SDL_Surface* pArrowStrip = GetHDCursorStripForTheme( (const UINT8*)"CURSORS\\cursor.sti", srcTheme );
	SDL_Surface* pTargetStrip = GetHDCursorStripForTheme( (const UINT8*)"CURSORS\\cur_targ.sti", srcTheme );
	if ( !pArrowStrip && !pTargetStrip )
		return FALSE;

	UINT32 uiPitchBYTES = 0;
	UINT16* pDestBuf = (UINT16*)LockVideoSurface( uiDestBuffer, &uiPitchBYTES );
	if ( !pDestBuf || uiPitchBYTES == 0 )
		return FALSE;

	const UINT32 pitchWords = uiPitchBYTES >> 1;
	if ( pArrowStrip )
	{
		BlitPreviewCell565( pDestBuf, pitchWords, dstX, dstY + 2, 26, 26, pArrowStrip, 2, isRetro );
	}
	if ( pTargetStrip )
	{
		BlitPreviewCell565( pDestBuf, pitchWords, dstX + 30, dstY, 30, 30, pTargetStrip, 0, isRetro );
	}
	UnLockVideoSurface( uiDestBuffer );
	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////////////////////////

BOOLEAN SetCurrentCursorFromDatabase( UINT32 uiCursorIndex	)
{

	BOOLEAN				ReturnValue = TRUE;
	UINT16				usSubIndex;
	CursorData		*pCurData;
	CursorImage		*pCurImage;
	UINT32				cnt;
	INT16					sCenterValX, sCenterValY;
	HVOBJECT			hVObject;
	ETRLEObject *pTrav;
	UINT16				usEffHeight, usEffWidth;

	s_LastRequestedCursorIndex = uiCursorIndex;
	s_bHasLastRequestedCursor = TRUE;

	if ( gfCursorDatabaseInit )
	{
		// If the current cursor is the first index, disable cursors

		if ( uiCursorIndex == VIDEO_NO_CURSOR )
		{
			EraseMouseCursor( );
			ClearHDCursorBuffer( );

			SetMouseCursorProperties( 0, 0, 5, 5 );
			DirtyCursor( );

			//EnableCursor( FALSE );

		}
		else
		{
			// CHECK FOR EXTERN CURSOR
			if ( uiCursorIndex == EXTERN_CURSOR || uiCursorIndex == EXTERN2_CURSOR	)
			{
				INT16 sSubX, sSubY;
				HVOBJECT			hVObjectTemp;
				ETRLEObject *pTravTemp;

				// Erase old cursor
				EraseMouseCursor( );
				ClearHDCursorBuffer( );

				if ( uiCursorIndex == EXTERN2_CURSOR )
				{
					// Get ETRLE values
					GetVideoObject( &hVObject, guiExtern2Vo );
					pTrav = &(hVObject->pETRLEObject[ gusExtern2VoSubIndex ] );
				}
				else
				{
					// Get ETRLE values
					GetVideoObject( &hVObject, guiExternVo );
					pTrav = &(hVObject->pETRLEObject[ gusExternVoSubIndex ] );
				}

				// Determine center
				sCenterValX = 0;
				sCenterValY = 0;

				// Effective height
				usEffHeight = pTrav->usHeight + pTrav->sOffsetY;
				usEffWidth	= pTrav->usWidth + pTrav->sOffsetX;


				// ATE: Check for extern 2nd...
				if ( uiCursorIndex == EXTERN2_CURSOR )
				{
					BltVideoObjectOutlineFromIndex( MOUSE_BUFFER, guiExtern2Vo, gusExtern2VoSubIndex, 0, 0, 0, FALSE );

					// Get ETRLE values
					GetVideoObject( &hVObjectTemp, guiExternVo );
					pTravTemp = &(hVObjectTemp->pETRLEObject[ gusExternVoSubIndex ] );

					sSubX = ( pTrav->usWidth - pTravTemp->usWidth - pTravTemp->sOffsetX ) / 2;
					sSubY = ( pTrav->usHeight - pTravTemp->usHeight - pTravTemp->sOffsetY ) / 2;

					BltVideoObjectOutlineFromIndex( MOUSE_BUFFER, guiExternVo, gusExternVoSubIndex, sSubX, sSubY, 0, FALSE );

				}
				else
				{
					BltVideoObjectOutlineFromIndex( MOUSE_BUFFER, guiExternVo, gusExternVoSubIndex, 0, 0, 0, FALSE );
				}

				// Hook into hook function (capture delta pixels from MOUSE_BUFFER onto HD RGBA cursor)
				if ( gMouseBltOverride != NULL )
				{
					UINT16 preSnap[MAX_CURSOR_WIDTH * MAX_CURSOR_HEIGHT] = {};
					if (g_MouseRGBAActive)
					{
						UINT32 pitchPre = 0;
						const UINT16* pPre = (const UINT16*)LockMouseBuffer(&pitchPre);
						if (pPre)
						{
							UINT32 wordsPre = pitchPre >> 1;
							for (int y = 0; y < MAX_CURSOR_HEIGHT; ++y)
								memcpy(preSnap + y * MAX_CURSOR_WIDTH, pPre + (size_t)y * wordsPre, MAX_CURSOR_WIDTH * sizeof(UINT16));
							UnlockMouseBuffer();
						}
					}

					gMouseBltOverride( );

					if (g_MouseRGBAActive)
					{
						UINT32 pitchPost = 0;
						const UINT16* pPost = (const UINT16*)LockMouseBuffer(&pitchPost);
						if (pPost)
						{
							UINT32 wordsPost = pitchPost >> 1;
							for (int y = 0; y < MAX_CURSOR_HEIGHT; ++y)
							{
								const UINT16* pRow = pPost + (size_t)y * wordsPost;
								const UINT16* pOld = preSnap + y * MAX_CURSOR_WIDTH;
								for (int x = 0; x < MAX_CURSOR_WIDTH; ++x)
								{
									UINT16 c = pRow[x];
									if (c != pOld[x] && c != 0)
									{
										UINT32 r = (UINT32)(((c >> 11) & 0x1Fu) * 255u / 31u);
										UINT32 g = (UINT32)(((c >> 5)  & 0x3Fu) * 255u / 63u);
										UINT32 b = (UINT32)((c & 0x1Fu) * 255u / 31u);
										UINT32 rgba = (0xFFu << 24) | (b << 16) | (g << 8) | r;
										for (int sy = 0; sy < HD_CURSOR_SCALE; ++sy)
										{
											UINT32* dst = g_MouseRGBABuffer + (size_t)(y * HD_CURSOR_SCALE + sy) * HD_BUF_W + (x * HD_CURSOR_SCALE);
											for (int sx = 0; sx < HD_CURSOR_SCALE; ++sx)
												dst[sx] = rgba;
										}
									}
								}
							}
							UnlockMouseBuffer();
						}
					}
				}


				SetMouseCursorProperties( (INT16)(usEffWidth/2), (INT16)(usEffHeight/2), (UINT16)(usEffHeight), (UINT16)(usEffWidth ) );
				DirtyCursor( );

			}
			else
			{
				pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

				// First check if we are a differnet curosr...
				if ( uiCursorIndex != guiOldSetCursor )
				{
					// OK, check if we are a delay cursor...
					if ( pCurData->bFlags & DELAY_START_CURSOR )
					{
						guiDelayTimer = GetTickCount( );
					}
				}

				guiOldSetCursor = uiCursorIndex;

				// Olny update if delay timer has elapsed...
				if ( pCurData->bFlags & DELAY_START_CURSOR )
				{
					if ( ( GetTickCount( ) - guiDelayTimer ) < 1000 )
					{
						EraseMouseCursor( );

						SetMouseCursorProperties( 0, 0, 5, 5 );
						DirtyCursor( );

						return( TRUE );
					}
				}


				//
				// Call LoadCursorData to make sure that the video object is loaded
				//
				LoadCursorData(uiCursorIndex);

				// Erase old cursor
				EraseMouseCursor( );
				ClearHDCursorBuffer( );
				// NOW ACCOMODATE COMPOSITE CURSORS
				pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

				for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
				{

					// Check if we are a flashing cursor!
					if ( pCurData->bFlags & CURSOR_TO_FLASH )
					{
						if ( cnt <= 1 )
						{
							if ( pCurData->bFlashIndex != cnt )
							{
								continue;
							}
						}
					}
					// Check if we are a sub cursor!
					// IN this case, do all frames but
					// skip the 1st or second!

					if ( pCurData->bFlags & CURSOR_TO_SUB_CONDITIONALLY )
					{
						if ( pCurData->bFlags & CURSOR_TO_FLASH )
						{
							if ( cnt <= 1 )
							{
								if ( pCurData->bFlashIndex != cnt )
								{
									continue;
								}
							}
						}
						else if ( pCurData->bFlags & CURSOR_TO_FLASH2 )
						{
							if ( cnt <= 2 && cnt > 0 )
							{
								if ( pCurData->bFlashIndex != cnt )
								{
									continue;
								}
							}
						}
						else
						{
							if ( cnt <= 1 )
							{
								if ( pCurData->bFlashIndex != cnt )
								{
									continue;
								}
							}
						}
					}

					pCurImage = &( pCurData->Composites[ cnt ] );

					// Adjust sub-index if cursor is animated
					if ( gpCursorFileDatabase[ pCurImage->uiFileIndex].ubFlags & ANIMATED_CURSOR )
					{
						usSubIndex = (UINT16)pCurImage->uiCurrentFrame;
					}
					else
					{
						usSubIndex = pCurImage->uiSubIndex;
					}

					if ( pCurImage->usPosX != HIDE_SUBCURSOR && pCurImage->usPosY != HIDE_SUBCURSOR )
					{
						UINT16 usStiSubIndex = usSubIndex;
						if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject != NULL &&
						     gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject->usNumberOfObjects > 0 )
						{
							usStiSubIndex = (UINT16)( usSubIndex % gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject->usNumberOfObjects );
						}

						// Blit cursor at position in mouse buffer
						if ( gpCursorFileDatabase[ pCurImage->uiFileIndex].ubFlags & USE_OUTLINE_BLITTER )
						{
							ReturnValue = BltToMouseCursorFromVObjectWithOutline( gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject , usStiSubIndex, pCurImage->usPosX, pCurImage->usPosY );
						}
						else
						{
							ReturnValue = BltToMouseCursorFromVObject( gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject , usStiSubIndex, pCurImage->usPosX, pCurImage->usPosY );
						}
						if ( !ReturnValue )
						{
							return( FALSE );
						}

						if ( !( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR ) &&
						     gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject != NULL )
						{
							UINT16 hdW = 0, hdH = 0;
							ETRLEObject* pLayerTrav = &( gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject->pETRLEObject[ usStiSubIndex ] );
							GetHDCursorLogicalSize( &gpCursorFileDatabase[ pCurImage->uiFileIndex ], pLayerTrav, &hdW, &hdH );
							// Render HD square cells at canonical composite coordinates without legacy STI frame offset jitter
							if ( BlitHDCursorLayer( &gpCursorFileDatabase[ pCurImage->uiFileIndex ], usSubIndex,
							                        pCurImage->usPosX,
							                        pCurImage->usPosY,
							                        hdW, hdH ) )
							{
								g_MouseRGBAActive = TRUE;
							}
						}

					}

					//if ( pCurData->bFlags & CURSOR_TO_FLASH )
					//{
					//	break;
					//}
				}

				// Hook into hook function (capture delta pixels from MOUSE_BUFFER onto HD RGBA cursor)
				if ( gMouseBltOverride != NULL )
				{
					UINT16 preSnap[MAX_CURSOR_WIDTH * MAX_CURSOR_HEIGHT] = {};
					if (g_MouseRGBAActive)
					{
						UINT32 pitchPre = 0;
						const UINT16* pPre = (const UINT16*)LockMouseBuffer(&pitchPre);
						if (pPre)
						{
							UINT32 wordsPre = pitchPre >> 1;
							for (int y = 0; y < MAX_CURSOR_HEIGHT; ++y)
								memcpy(preSnap + y * MAX_CURSOR_WIDTH, pPre + (size_t)y * wordsPre, MAX_CURSOR_WIDTH * sizeof(UINT16));
							UnlockMouseBuffer();
						}
					}

					gMouseBltOverride( );

					if (g_MouseRGBAActive)
					{
						UINT32 pitchPost = 0;
						const UINT16* pPost = (const UINT16*)LockMouseBuffer(&pitchPost);
						if (pPost)
						{
							UINT32 wordsPost = pitchPost >> 1;
							for (int y = 0; y < MAX_CURSOR_HEIGHT; ++y)
							{
								const UINT16* pRow = pPost + (size_t)y * wordsPost;
								const UINT16* pOld = preSnap + y * MAX_CURSOR_WIDTH;
								for (int x = 0; x < MAX_CURSOR_WIDTH; ++x)
								{
									UINT16 c = pRow[x];
									if (c != pOld[x] && c != 0)
									{
										UINT32 r = (UINT32)(((c >> 11) & 0x1Fu) * 255u / 31u);
										UINT32 g = (UINT32)(((c >> 5)  & 0x3Fu) * 255u / 63u);
										UINT32 b = (UINT32)((c & 0x1Fu) * 255u / 31u);
										UINT32 rgba = (0xFFu << 24) | (b << 16) | (g << 8) | r;
										for (int sy = 0; sy < HD_CURSOR_SCALE; ++sy)
										{
											UINT32* dst = g_MouseRGBABuffer + (size_t)(y * HD_CURSOR_SCALE + sy) * HD_BUF_W + (x * HD_CURSOR_SCALE);
											for (int sx = 0; sx < HD_CURSOR_SCALE; ++sx)
												dst[sx] = rgba;
										}
									}
								}
							}
							UnlockMouseBuffer();
						}
					}
				}


				sCenterValX = pCurData->sOffsetX;
				sCenterValY = pCurData->sOffsetY;

				SetMouseCursorProperties( sCenterValX, (INT16)( sCenterValY + gsGlobalCursorYOffset ), 	pCurData->usHeight, 	pCurData->usWidth );
				// TODO(HW-cursor/SDL3): when the per-frame save/restore blit of gpMouseCursor into the
				// backbuffer is replaced by a hardware cursor (SDL_CreateColorCursor on MOUSE_BUFFER
				// capture, cached by generation counter through DirtyCursor), scale the exported bitmap
				// AND the hotspot by the letterbox viewport scale so the cursor keeps the same on-screen
				// size as the scaled game frame, plus a user-facing cursor-size multiplier (accessibility,
				// like DOOM/Windows cursor size). Clamp the hotspot to the rendered bitmap bounds.
				DirtyCursor( );
			}
		}
	}
	else
	{
		ClearHDCursorBuffer( );
		if ( uiCursorIndex == VIDEO_NO_CURSOR )
		{
			EraseMouseCursor( );

			SetMouseCursorProperties( 0, 0, 5, 5 );
			DirtyCursor( );

			//EnableCursor( FALSE );

		}
		else
		{

			SetCurrentCursor( (UINT16)uiCursorIndex, 0, 0 );
			ReturnValue = TRUE;
		}
	}

	return ( ReturnValue );

}

void SetMouseBltHook( MOUSEBLT_HOOK pMouseBltOverride )
{
	gMouseBltOverride = pMouseBltOverride;
}


// Sets an external video object as cursor file data....
void SetExternVOData( UINT32 uiCursorIndex, HVOBJECT hVObject, UINT16 usSubIndex )
{
	CursorData		*pCurData;
	CursorImage		*pCurImage;
	UINT32				cnt;

	pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

	for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
	{
		pCurImage = &( pCurData->Composites[ cnt ] );

		if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR )
		{
			// OK, set Video Object here....

			// If loaded, unload...
			UnLoadCursorData( uiCursorIndex );

			// Set extern vo
			gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject = hVObject;
			pCurImage->uiSubIndex = usSubIndex;


			// Reload....
			LoadCursorData( uiCursorIndex );
		}
	}
}


void RemoveExternVOData( UINT32 uiCursorIndex )
{
	CursorData		*pCurData;
	CursorImage		*pCurImage;
	UINT32				cnt;

	pCurData = &( gpCursorDatabase[ uiCursorIndex ] );

	for ( cnt = 0; cnt < pCurData->usNumComposites; cnt++ )
	{
		pCurImage = &( pCurData->Composites[ cnt ] );

		if ( gpCursorFileDatabase[ pCurImage->uiFileIndex ].ubFlags & USE_EXTERN_VO_CURSOR )
		{
			gpCursorFileDatabase[ pCurImage->uiFileIndex ].hVObject = NULL;
		}

	}
}


///////////////////////////////////////////////////////////////////////////////////////////////////
