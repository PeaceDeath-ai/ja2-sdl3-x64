//**************************************************************************
//
// Filename :	MemMan.cpp
//
//	Purpose :	function definitions for the memory manager
//
// Modification history :
//
//		11sep96:HJH	- Creation
//	29may97:ARM - Fix & improve MemDebugCounter handling, logging of
//					MemAlloc/MemFree, and reporting of any errors
//
//**************************************************************************

//**************************************************************************
//
//				Includes
//
//**************************************************************************

	#include "types.h"
	#include <windows.h>
	#include <malloc.h>
	#include <stdlib.h>
	#include <string.h>
	#include <new>
	#include <intrin.h>
	#include "MemMan.h"
	#include "DEBUG.H"
	#include <stdio.h>
	#include "sgp_logger.h"
	#include "DebugConsole.h"
	#ifdef _DEBUG
		#include <crtdbg.h>
	#endif


#ifdef _DEBUG
	//#define DEBUG_MEM_LEAKS // turns on tracking of every MemAlloc and MemFree!
#endif

//**************************************************************************
//
//				Variables
//
//**************************************************************************

#include "MessageBoxScreen.h"
STR16 gzJA2ScreenNames[] =
{
	L"EDIT_SCREEN",
	L"SAVING_SCREEN",
	L"LOADING_SCREEN",
	L"ERROR_SCREEN",
	L"INIT_SCREEN",
	L"GAME_SCREEN",
	L"ANIEDIT_SCREEN",
	L"PALEDIT_SCREEN",
	L"DEBUG_SCREEN",
	L"MAP_SCREEN",
	L"LAPTOP_SCREEN",
	L"LOADSAVE_SCREEN",
	L"MAPUTILITY_SCREEN",
	L"FADE_SCREEN",
	L"MSG_BOX_SCREEN",
	L"MAINMENU_SCREEN",
	L"AUTORESOLVE_SCREEN",
	L"SAVE_LOAD_SCREEN",
	L"OPTIONS_SCREEN",
	L"SHOPKEEPER_SCREEN",
	L"SEX_SCREEN",
	L"GAME_INIT_OPTIONS_SCREEN",
	L"DEMO_EXIT_SCREEN",
	L"INTRO_SCREEN",
	L"CREDIT_SCREEN",
#ifdef JA2BETAVERSION
	L"AIVIEWER_SCREEN",
	L"QUEST_DEBUG_SCREEN",
#endif
};

#ifdef EXTREME_MEMORY_DEBUGGING
	typedef struct MEMORY_NODE
	{
		PTR pBlock;
		struct MEMORY_NODE *next, *prev;
		UINT8	*pCode;
		UINT32 uiSize;
	}MEMORY_NODE;

	MEMORY_NODE	*gpMemoryHead = NULL;
	MEMORY_NODE	*gpMemoryTail = NULL;
	UINT32				guiMemoryNodes = 0;
	UINT32				guiTotalMemoryNodes = 0;
#endif

static BOOLEAN gfMemDebug = TRUE;
// debug variable for total memory currently allocated
UINT32	guiMemTotal = 0;
UINT32	guiMemAlloced = 0;
UINT32	guiMemFreed = 0;
UINT32	MemDebugCounter = 0;
BOOLEAN fMemManagerInit = FALSE;

//**************************************************************************
//
//				Function Prototypes
//
//**************************************************************************

void			DebugPrint( void );

//**************************************************************************
//
//				Functions
//
//**************************************************************************

//**************************************************************************
//
// MemInit
//
//
//
// Parameter List :
// Return Value :
// Modification history :
//
//		12sep96:HJH		->modified for use by Wizardry
//
//**************************************************************************

BOOLEAN InitializeMemoryManager( void )
{
	// Register the memory manager with the debugger
	RegisterDebugTopic(TOPIC_MEMORY_MANAGER, "Memory Manager");
	MemDebugCounter = 0;
	guiMemTotal = 0;
	guiMemAlloced = 0;
	guiMemFreed = 0;
	fMemManagerInit = TRUE;

	#ifdef EXTREME_MEMORY_DEBUGGING
		gpMemoryHead = NULL;
		gpMemoryTail = NULL;
		guiMemoryNodes = 0;
		guiTotalMemoryNodes = 0;
	#endif

	return(TRUE);
}

//**************************************************************************
//
// MemDebug
//
//		To set whether or not we should print debug info.
//
// Parameter List :
// Return Value :
// Modification history :
//
//		12sep96:HJH		->modified for use by Wizardry
//
//**************************************************************************

void MemDebug( BOOLEAN f )
{
	gfMemDebug = f;
}

//**************************************************************************
//
// MemShutdown
//
//		Shuts down the memory manager.
//
// Parameter List :
// Return Value :
// Modification history :
//
//		12sep96:HJH		->modified for use by Wizardry
//
//**************************************************************************

void ShutdownMemoryManager( void )
{
	if ( MemDebugCounter != 0 )
	{
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String(" "));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String(" "));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("	>>>>> MEMORY LEAK DETECTED!!! <<<<<	"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("%d memory blocks still allocated", MemDebugCounter ));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("%d bytes memory total STILL allocated", guiMemTotal ));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("%d bytes memory total was allocated", guiMemAlloced));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("%d bytes memory total was freed", guiMemFreed));

		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String(" "));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("***** WARNING - WARNING - WARNING *****"));
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String(" "));

		#ifndef EXTREME_MEMORY_DEBUGGING
			#ifdef JA2BETAVERSION
			{
				sgp::Logger_ID log_id = sgp::Logger::instance().createLogger();
				sgp::Logger::LogInstance memLeak = SGP_LOG(log_id);
				memLeak << sgp::endl << sgp::endl;
				memLeak << ">>>>> MEMORY LEAK DETECTED!!! <<<<<" << sgp::endl;
				memLeak << "	" << guiMemAlloced << " bytes memory total was allocated" << sgp::endl;
				memLeak << "- " << guiMemFreed << " bytes memory total was freed" << sgp::endl;
				memLeak << "_______________________________________________" << sgp::endl;
				memLeak << guiMemTotal << " bytes memory total STILL allocated" << sgp::endl;
				memLeak << MemDebugCounter << " memory blocks still allocated" << sgp::endl;
				memLeak << "guiScreenExitedFrom = " << gzJA2ScreenNames[ gMsgBox.uiExitScreen ] << sgp::endl;
				memLeak << sgp::endl << sgp::endl;
			}
			#endif
		#endif
	}


	UnRegisterDebugTopic( TOPIC_MEMORY_MANAGER, "Memory Manager Un-initialized" );

	fMemManagerInit = FALSE;
}


#ifdef _DEBUG

// ============================================================================
// Guard allocator  (diagnostic mode, opt-in: set JA2_GUARD_ALLOC=1)
// ----------------------------------------------------------------------------
// Purpose: name the OWNER of an out-of-bounds write instead of its victim.
//
// Layout of every block:
//   [ GUARD_HEADER 48B ][ user data uiSize ][ 32B canary 0xCD ]
//                        ^ pointer returned to the caller
//
// - An overrun smashes the canary; detected on free/realloc/scan.
// - An underrun smashes the header (magic dies); detected on free.
// - The header records file:line of the allocation, so the log names the code
//   that owns the block, not where the heap later exploded.
//
// Why not _CRTDBG_CHECK_ALWAYS_DF: it walks the entire heap on EVERY
// allocation (an ETRLE image load took 14+ seconds) and, in this multithreaded
// build, it races SDL_GPU/audio allocations and aborts without a report.
// This guard is O(1), thread-safe and only touches our own blocks.
// ============================================================================

#include <stdint.h>

#define GUARD_MAGIC        0x4744424Du   // 'DBMG' - live block
#define GUARD_CANARY_LEN   32
#define GUARD_CANARY_BYTE  0xCD

#pragma pack(push, 16)
typedef struct GUARD_HEADER
{
	uint32_t uiMagic;          // GUARD_MAGIC while alive
	uint32_t uiSize;           // size requested by the caller
	const char* pFile;         // owner: allocation site
	int32_t   iLine;           // owner: allocation line
	int32_t   iCanaryLen;      // GUARD_CANARY_LEN
	uint32_t  uiSeq;           // allocation order, useful in reports
	struct GUARD_HEADER* pPrev;
	struct GUARD_HEADER* pNext;
	void*     pRetAddr;        // _ReturnAddress() of the allocator, for new/malloc
} GUARD_HEADER;                // 56 bytes on x64 -> user pointer stays 16-byte aligned
#pragma pack(pop)

static GUARD_HEADER* gpGuardHead = NULL;
static GUARD_HEADER* gpGuardTail = NULL;
static UINT32        guiGuardBlocks = 0;
static UINT32        guiGuardSeq = 0;
static CRITICAL_SECTION g_GuardCS;
static volatile LONG    g_GuardCSInit = 0;
static int           g_GuardEnabled = -1;   // -1 = not resolved yet
static DWORD         g_GuardEnableAtTick = 0; // 0 = no delay / already due

static void GuardLockInit(void)
{
	if (InterlockedCompareExchange(&g_GuardCSInit, 1, 0) == 0)
		InitializeCriticalSection(&g_GuardCS);
}

static BOOLEAN GuardEnabled(void)
{
	if (g_GuardEnabled < 0)
	{
		// Opt-in only: this must never slow down or destabilise a normal run.
		const char* pEnv = getenv("JA2_GUARD_ALLOC");
		g_GuardEnabled = (pEnv != NULL && *pEnv != 0 && *pEnv != '0') ? 1 : 0;
		if (g_GuardEnabled)
		{
			const char* pDelay = getenv("JA2_GUARD_ALLOC_DELAY");
			const int iDelaySec = (pDelay != NULL) ? atoi(pDelay) : 0;
			g_GuardEnableAtTick = (iDelaySec > 0) ? (GetTickCount() + (DWORD)(iDelaySec * 1000)) : 0;
		}
	}
	if (!g_GuardEnabled)
		return FALSE;
	if (g_GuardEnableAtTick != 0)
	{
		if ((LONG)(GetTickCount() - g_GuardEnableAtTick) < 0)
			return FALSE;
		g_GuardEnableAtTick = 0; // delay elapsed, stay enabled
	}
	return TRUE;
}

static UINT8* GuardUser(GUARD_HEADER* pHeader)
{
	return ((UINT8*)pHeader) + sizeof(GUARD_HEADER);
}

static BOOLEAN GuardCanaryIntact(GUARD_HEADER* pHeader)
{
	const UINT8* pCanary;
	int i;

	// Sanity bound: a corrupted header can carry a wild uiSize and make us read
	// into unmapped memory. Treat that as "not intact" - the caller reports it.
	if (pHeader->uiSize > (64u * 1024u * 1024u))
		return FALSE;

	pCanary = GuardUser(pHeader) + pHeader->uiSize;
	for (i = 0; i < GUARD_CANARY_LEN; ++i)
	{
		if (pCanary[i] != GUARD_CANARY_BYTE)
			return FALSE;
	}
	return TRUE;
}

// Report an overflow with the owner's file:line and the first bad byte offset.
// Reentrancy guard: DBGC/fprintf may allocate in the CRT, so never report from
// inside a report. TLS is cheap and avoids deadlock/recursion.
static __declspec(thread) int g_InGuardReport = 0;

static void GuardReportOverflow(GUARD_HEADER* pHeader, const char* pcWhen, const char* pcBy, INT32 iByLine)
{
	const UINT8* pCanary;
	int iBad = -1;
	int i;
	char msg[512];

	if (g_InGuardReport)
		return;
	g_InGuardReport = 1;

	pCanary = GuardUser(pHeader) + pHeader->uiSize;
	for (i = 0; i < GUARD_CANARY_LEN; ++i)
	{
		if (pCanary[i] != GUARD_CANARY_BYTE) { iBad = i; break; }
	}

	// Raw OutputDebugStringA + DBGC: the ODS path does not touch the CRT heap.
	_snprintf_s(msg, sizeof(msg), _TRUNCATE,
		"[GUARD] OVERFLOW %s: owner=%s:%d size=%u seq=%u firstBadByte=+%d ret=0x%p (by %s:%d)",
		pcWhen ? pcWhen : "?",
		pHeader->pFile ? pHeader->pFile : "?", (int)pHeader->iLine,
		(unsigned)pHeader->uiSize, (unsigned)pHeader->uiSeq,
		iBad, pHeader->pRetAddr, pcBy ? pcBy : "?", (int)iByLine);
	OutputDebugStringA(msg);
	OutputDebugStringA("\n");
	DBGC(0, "%s", msg);

	g_InGuardReport = 0;
}

static PTR GuardAlloc(UINT32 uiSize, const STR8 pcFile, INT32 iLine, void* pRetAddr)
{
	GUARD_HEADER* pHeader;
	UINT8* pUser;
	size_t uiTotal;

	uiTotal = sizeof(GUARD_HEADER) + (size_t)uiSize + GUARD_CANARY_LEN;
	pHeader = (GUARD_HEADER*)_aligned_malloc(uiTotal, 16);
	if (pHeader == NULL)
		return NULL;

	pHeader->uiMagic = GUARD_MAGIC;
	pHeader->uiSize = uiSize;
	pHeader->pFile = pcFile;
	pHeader->iLine = iLine;
	pHeader->iCanaryLen = GUARD_CANARY_LEN;
	pHeader->pRetAddr = pRetAddr;

	GuardLockInit();
	EnterCriticalSection(&g_GuardCS);
	pHeader->uiSeq = ++guiGuardSeq;
	pHeader->pPrev = gpGuardTail;
	pHeader->pNext = NULL;
	if (gpGuardTail != NULL)
		gpGuardTail->pNext = pHeader;
	else
		gpGuardHead = pHeader;
	gpGuardTail = pHeader;
	++guiGuardBlocks;
	LeaveCriticalSection(&g_GuardCS);

	pUser = GuardUser(pHeader);
	memset(pUser + uiSize, GUARD_CANARY_BYTE, GUARD_CANARY_LEN);
	return pUser;
}

// Returns TRUE and the header if the pointer came from GuardAlloc.
// Reads memory before the block, so it must be fault-protected: a foreign
// pointer (CRT block, GPU buffer) may point at the very start of a page.
static BOOLEAN GuardIsOurs(PTR ptr, GUARD_HEADER** ppHeader)
{
	GUARD_HEADER* pHeader;
	BOOLEAN fOurs = FALSE;

	pHeader = (GUARD_HEADER*)(((UINT8*)ptr) - sizeof(GUARD_HEADER));
	__try
	{
		fOurs = (pHeader->uiMagic == GUARD_MAGIC) ? TRUE : FALSE;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		fOurs = FALSE;
	}

	if (fOurs)
		*ppHeader = pHeader;
	return fOurs;
}

static void GuardUnlink(GUARD_HEADER* pHeader)
{
	GuardLockInit();
	EnterCriticalSection(&g_GuardCS);
	if (pHeader->pPrev != NULL) pHeader->pPrev->pNext = pHeader->pNext; else gpGuardHead = pHeader->pNext;
	if (pHeader->pNext != NULL) pHeader->pNext->pPrev = pHeader->pPrev; else gpGuardTail = pHeader->pPrev;
	if (guiGuardBlocks > 0) --guiGuardBlocks;
	LeaveCriticalSection(&g_GuardCS);
}

static void GuardFree(GUARD_HEADER* pHeader, const STR8 pcFile, INT32 iLine)
{
	if (!GuardCanaryIntact(pHeader))
		GuardReportOverflow(pHeader, "on free", pcFile, iLine);

	GuardUnlink(pHeader);
	pHeader->uiMagic = 0;                 // poison: a double free is caught
	_aligned_free(pHeader);
}

// Walk every live guard block and verify its canary. Cheap (no heap walk:
// only our own registry) and safe to call from a checkpoint.
void MemGuardScan(const char* pcTag)
{
	GUARD_HEADER* pHeader;
	UINT32 uiBad = 0;
	UINT32 uiTotal = 0;

	if (!GuardEnabled())
		return;

	GuardLockInit();
	EnterCriticalSection(&g_GuardCS);
	for (pHeader = gpGuardHead; pHeader != NULL; pHeader = pHeader->pNext)
	{
		++uiTotal;

		// A corrupted node (zeroed header, smashed magic) means the list is no
		// longer trustworthy; keep reporting but stop walking before we follow a
		// wild pNext into an infinite loop or an AV.
		if (pHeader->uiMagic != GUARD_MAGIC)
		{
			++uiBad;
			DBGC(0, "[GUARD] scan '%s': CORRUPT NODE at #%u ptr=%p magic=0x%08X size=%u seq=%u - stopping walk",
				pcTag ? pcTag : "?", (unsigned)uiTotal, (void*)pHeader,
				(unsigned)pHeader->uiMagic, (unsigned)pHeader->uiSize, (unsigned)pHeader->uiSeq);
			break;
		}

		if (!GuardCanaryIntact(pHeader))
		{
			++uiBad;
			GuardReportOverflow(pHeader, "scan", pcTag ? pcTag : "?", 0);
		}

		// Hard cap: with global operator new hooked there can be millions of
		// live blocks; a full walk under the lock freezes the game. Sample the
		// head of the list (oldest blocks) which is where long-lived overruns
		// accumulate, then stop.
		if (uiTotal >= 200000u)
		{
			DBGC(0, "[GUARD] scan '%s': capped at %u blocks (total live=%u) - partial scan",
				pcTag ? pcTag : "?", (unsigned)uiTotal, (unsigned)guiGuardBlocks);
			break;
		}
	}
	LeaveCriticalSection(&g_GuardCS);

	DBGC(0, "[GUARD] scan '%s': %u checked, %u bad (live=%u)",
		pcTag ? pcTag : "?", (unsigned)uiTotal, (unsigned)uiBad, (unsigned)guiGuardBlocks);
}

PTR MemAllocReal( UINT32 uiSize, const STR8 pcFile, INT32 iLine )
{
	PTR	ptr;

	if( !uiSize )
	{
		return NULL;
	}

	if ( !fMemManagerInit )
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemAlloc: Warning -- Memory manager not initialized -- Line %d in %s", iLine, pcFile) );


	if (GuardEnabled())
	{
		ptr = GuardAlloc(uiSize, pcFile, iLine, _ReturnAddress());
	}
	else
	{
		ptr = _malloc_dbg( uiSize, _NORMAL_BLOCK, pcFile, iLine );
	}

	if (ptr != NULL)
	{
		guiMemTotal	+= uiSize;
		guiMemAlloced += uiSize;
		MemDebugCounter++;
	}
	else
	{
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemAlloc failed: %d bytes (line %d file %s)", uiSize, iLine, pcFile) );
	}

#ifdef DEBUG_MEM_LEAKS
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_1, String("MemAlloc %p: %d bytes (line %d file %s)", ptr, uiSize, iLine, pcFile) );
#endif

	return( ptr );
}


void MemFreeReal( PTR ptr, const STR8 pcFile, INT32 iLine )
{
	UINT32 uiSize;

	if ( !fMemManagerInit )
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemFree: Warning -- Memory manager not initialized -- Line %d in %s", iLine, pcFile) );

	if (ptr != NULL)
	{
		GUARD_HEADER* pGuard = NULL;

		if (GuardEnabled() && GuardIsOurs(ptr, &pGuard))
		{
			uiSize = pGuard->uiSize;
			guiMemTotal -= uiSize;
			guiMemFreed += uiSize;
			GuardFree(pGuard, pcFile, iLine);
		}
		else
		{
		// The debug CRT aborts inside _msize()/free_dbg() when the pointer does not
		// belong to a live block, which hides the actual corruption. Report it and
		// bail out instead, so the offending caller is named in the log.
		if (!_CrtIsValidHeapPointer(ptr))
		{
			DBGC(0, "[MEM] MemFree on INVALID heap pointer %p (caller %s:%d) - skipped",
				(void*)ptr, pcFile ? pcFile : "?", (int)iLine);
			MemDebugCounter--;
			return;
		}
		__try
		{
			uiSize = _msize(ptr);
			guiMemTotal -= uiSize;
			guiMemFreed += uiSize;
			_free_dbg( ptr, _NORMAL_BLOCK );
		}
		__except (EXCEPTION_EXECUTE_HANDLER)
		{
			DBGC(0, "[MEM] MemFree EXCEPTION during _msize/_free_dbg ptr=%p (caller %s:%d) - skipped",
				(void*)ptr, pcFile ? pcFile : "?", (int)iLine);
			MemDebugCounter--;
			return;
		}
		}

#ifdef DEBUG_MEM_LEAKS
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_1, String("MemFree	%p: %d bytes (line %d file %s)", ptr, uiSize, iLine, pcFile) );
#endif
	}
	else
	{
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemFree ERROR: NULL ptr received (line %d file %s)", iLine, pcFile) );
	}

	// count even a NULL ptr as a MemFree, not because it's really a memory leak, but because it is still an error of some
	// sort (nobody should ever be freeing NULL pointers), and this will help in tracking it down if the above DbgMessage
	// is not noticed.
	MemDebugCounter--;
}


PTR MemReallocReal( PTR ptr, UINT32 uiSize, const STR8 pcFile, INT32 iLine )
{
	PTR	ptrNew;
	UINT32 uiOldSize = 0;


	if ( !fMemManagerInit )
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemRealloc: Warning -- Memory manager not initialized -- Line %d in %s", iLine, pcFile) );

	if (GuardEnabled())
	{
		GUARD_HEADER* pGuard = NULL;

		if (ptr == NULL)
		{
			return MemAllocReal(uiSize, pcFile, iLine);
		}

		if (GuardIsOurs(ptr, &pGuard))
		{
			UINT32 uiCopy;

			uiOldSize = pGuard->uiSize;
			guiMemTotal -= uiOldSize;
			guiMemFreed += uiOldSize;
			MemDebugCounter--;

			ptrNew = GuardAlloc(uiSize, pcFile, iLine, _ReturnAddress());
			if (ptrNew == NULL)
			{
				guiMemTotal += uiOldSize;
				guiMemFreed -= uiOldSize;
				MemDebugCounter++;
				return NULL;
			}

			uiCopy = (uiOldSize < uiSize) ? uiOldSize : uiSize;
			memcpy(ptrNew, ptr, uiCopy);
			GuardFree(pGuard, pcFile, iLine);

			guiMemTotal += uiSize;
			guiMemAlloced += uiSize;
			MemDebugCounter++;
			return ptrNew;
		}
		// Not a guard block (allocated before the guard was enabled, or by the
		// CRT directly): fall through to the regular path below.
	}

	if(ptr != NULL)
	{
		uiOldSize = _msize(ptr);
		guiMemTotal -= uiOldSize;
		guiMemFreed += uiOldSize;
	MemDebugCounter--;
	}

	// Note that the ptr changes to ptrNew...
	ptrNew = _realloc_dbg( ptr, uiSize, _NORMAL_BLOCK, pcFile, iLine );
	if (ptrNew == NULL)
	{
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemReAlloc failed: ptr %d, %d->%d bytes (line %d file %s)", ptr, uiOldSize, uiSize, iLine, pcFile) );
		if ( uiSize != 0 )
		{
			// ptr is left untouched, so undo the math above
			guiMemTotal += uiOldSize;
			guiMemFreed -= uiOldSize;
			MemDebugCounter++;
		}
	}
	else
	{
#ifdef DEBUG_MEM_LEAKS
		DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_1, String("MemRealloc %p: Resizing %d bytes to %d bytes (line %d file %s) - New ptr %p", ptr, uiOldSize, uiSize, iLine, pcFile, ptrNew ) );
#endif

		guiMemTotal	+= uiSize;
		guiMemAlloced += uiSize;
		MemDebugCounter++;
	}

	return( ptrNew );
}

// ---------------------------------------------------------------------------
// Global operator new/delete guard wrappers (debug, opt-in via JA2_GUARD_ALLOC).
// Catches overruns in STL/new-allocated objects that bypass MemMan.
//
// MemMan.h defines `#define new NEW(_NORMAL_BLOCK, __FILE__, __LINE__)` for
// debug tracking; that macro would mangle these operator definitions, so we
// suspend it for this block only.
// ---------------------------------------------------------------------------
#pragma push_macro("new")
#undef new

static void* GuardNewImpl(size_t uiSize, void* pRetAddr)
{
	void* p;

	if (uiSize == 0) uiSize = 1;

	if (GuardEnabled())
	{
		p = GuardAlloc((UINT32)uiSize, "operator new", 0, pRetAddr);
		if (p != NULL)
		{
			guiMemTotal += (UINT32)uiSize;
			guiMemAlloced += (UINT32)uiSize;
			MemDebugCounter++;
		}
		return p;
	}

	p = malloc(uiSize);
	return p;
}

static void GuardDeleteImpl(void* ptr, void* pRetAddr)
{
	GUARD_HEADER* pGuard = NULL;

	if (ptr == NULL)
		return;

	if (GuardEnabled() && GuardIsOurs(ptr, &pGuard))
	{
		UINT32 uiSize = pGuard->uiSize;
		guiMemTotal -= uiSize;
		guiMemFreed += uiSize;
		MemDebugCounter--;
		GuardFree(pGuard, "operator delete", 0);
		return;
	}

	// Not ours (guard off, or allocated before guard enabled, or by foreign
	// allocator). Fall back to free().
	free(ptr);
}

void* operator new(size_t uiSize)
{
	void* p = GuardNewImpl(uiSize, _ReturnAddress());
	if (p == NULL) throw std::bad_alloc();
	return p;
}

void* operator new[](size_t uiSize)
{
	void* p = GuardNewImpl(uiSize, _ReturnAddress());
	if (p == NULL) throw std::bad_alloc();
	return p;
}

void* operator new(size_t uiSize, const std::nothrow_t&) noexcept
{
	return GuardNewImpl(uiSize, _ReturnAddress());
}

void* operator new[](size_t uiSize, const std::nothrow_t&) noexcept
{
	return GuardNewImpl(uiSize, _ReturnAddress());
}

void operator delete(void* ptr) noexcept
{
	GuardDeleteImpl(ptr, _ReturnAddress());
}

void operator delete[](void* ptr) noexcept
{
	GuardDeleteImpl(ptr, _ReturnAddress());
}

void operator delete(void* ptr, size_t) noexcept
{
	GuardDeleteImpl(ptr, _ReturnAddress());
}

void operator delete[](void* ptr, size_t) noexcept
{
	GuardDeleteImpl(ptr, _ReturnAddress());
}

#pragma pop_macro("new")

#else

void MemGuardScan(const char* pcTag)
{
	(void)pcTag;
}

#endif


PTR MemAllocLocked( UINT32 uiSize )
{
	PTR	ptr;

	if ( !fMemManagerInit )
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemAllocLocked: Warning -- Memory manager not initialized!!! ") );


	ptr = VirtualAlloc( NULL, uiSize, MEM_COMMIT, PAGE_READWRITE );

	if ( ptr )
	{
	VirtualLock( ptr, uiSize );

		guiMemTotal	+= uiSize;
		guiMemAlloced += uiSize;
		MemDebugCounter++;
	}
	else
	{
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemAllocLocked failed: %d bytes", uiSize) );
	}

#ifdef DEBUG_MEM_LEAKS
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_1, String("MemAllocLocked %p: %d bytes", ptr, uiSize) );
#endif

	return( ptr );
}


void MemFreeLocked( PTR ptr, UINT32 uiSize )
{
	if ( !fMemManagerInit )
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemFreeLocked: Warning -- Memory manager not initialized!!! ") );


	if (ptr != NULL)
	{
	VirtualUnlock( ptr, uiSize );
	VirtualFree( ptr, 0, MEM_RELEASE );

		guiMemTotal -= uiSize;
		guiMemFreed += uiSize;
	}
	else
	{
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_0, String("MemFreeLocked ERROR: NULL ptr received, size %d", uiSize) );
	}

	// count even a NULL ptr as a MemFree, not because it's really a memory leak, but because it is still an error of some
	// sort (nobody should ever be freeing NULL pointers), and this will help in tracking it down if the above DbgMessage
	// is not noticed.
	MemDebugCounter--;

#ifdef DEBUG_MEM_LEAKS
	DbgMessage( TOPIC_MEMORY_MANAGER, DBG_LEVEL_1, String("MemFreeLocked	%p", ptr) );
#endif
}


//**************************************************************************
//
// MemGetFree
//
//
//
// Parameter List :
// Return Value :
// Modification history :
//
//		??sep96:HJH		->modified for use by Wizardry
//
//**************************************************************************

UINT32 MemGetFree( void )
{
	MEMORYSTATUS ms;

	ms.dwLength = sizeof(MEMORYSTATUS);
	GlobalMemoryStatus( &ms );

	return( ms.dwAvailPhys );
}


//**************************************************************************
//
// MemGetTotalSystem
//
//
//
// Parameter List :
// Return Value :
// Modification history :
//
//		May98:HJH		->Carter
//
//**************************************************************************

UINT32 MemGetTotalSystem( void )
{
	MEMORYSTATUS ms;

	ms.dwLength = sizeof(MEMORYSTATUS);
	GlobalMemoryStatus( &ms );

	return( ms.dwTotalPhys );
}


//**************************************************************************
//
// MemCheckPool
//
//
//
// Parameter List :
// Return Value :
// Modification history :
//
//		23sep96:HJH		->modified for use by Wizardry
//
//**************************************************************************

BOOLEAN MemCheckPool( void )
{
	BOOLEAN fRet = TRUE;

#ifdef _DEBUG

	fRet = _CrtCheckMemory();
	Assert( fRet );

#endif

	return(fRet);
}

#ifdef EXTREME_MEMORY_DEBUGGING

PTR MemAllocXDebug( UINT32 size, const STR8 szCodeString, INT32 iLineNum, void *pSpecial )
{
	PTR	ptr;
	UINT16 usLength;
	CHAR8 str[70];
	STR8 pStr;

	if( !size )
	{
		return NULL;
	}

	if( !pSpecial	)
	{
		ptr = malloc( size );
	}
	else
	{
		ptr = pSpecial;
	}

	if( ptr )
	{
		// Set into video object list
		if( gpMemoryHead )
		{ //Add node after tail
			gpMemoryTail->next = (MEMORY_NODE*)malloc( sizeof( MEMORY_NODE ) );
			Assert( gpMemoryTail->next ); //out of memory?
			gpMemoryTail->next->prev = gpMemoryTail;
			gpMemoryTail->next->next = NULL;
			gpMemoryTail = gpMemoryTail->next;
		}
		else
		{ //new list
			gpMemoryHead = (MEMORY_NODE*)malloc( sizeof( MEMORY_NODE ) );
			Assert( gpMemoryHead ); //out of memory?
			gpMemoryHead->prev = gpMemoryHead->next = NULL;
			gpMemoryTail = gpMemoryHead;
		}

		//record the code location of the calling creating function.
		pStr = strrchr( szCodeString, '\\' );
		pStr++;
		sprintf( str, "%s -- line(%d)", pStr, iLineNum );
		usLength = strlen( str ) + 1;
		gpMemoryTail->pCode = (UINT8*)malloc( usLength );
		memset( gpMemoryTail->pCode, 0, usLength );
		strcpy( (STR8)gpMemoryTail->pCode, str );

		//record the size
		gpMemoryTail->uiSize = size;

		//Set the hVObject into the node.
		gpMemoryTail->pBlock = ptr;

		guiMemoryNodes++;
		guiTotalMemoryNodes++;
	}
	return( ptr );
}

void MemFreeXDebug( PTR ptr, const STR8 szCodeString, INT32 iLineNum, void *pSpecial )
{
	MEMORY_NODE *curr;

	if( ptr )
	{
		curr = gpMemoryHead;
		while( curr )
		{
			if( curr->pBlock == ptr )
			{ //Found the node, so detach it and delete it.

				if( !pSpecial )
				{
					free( ptr );
				}

				if( curr == gpMemoryHead )
				{ //Advance the head, because we are going to remove the head node.
					gpMemoryHead = gpMemoryHead->next;
				}
				if( curr == gpMemoryTail )
				{ //Back up the tail, because we are going to remove the tail node.
					gpMemoryTail = gpMemoryTail->prev;
				}
				//Detach the node from the vobject list
				if( curr->next )
				{ //Make the prev node point to the next
					curr->next->prev = curr->prev;
				}
				if( curr->prev )
				{ //Make the next node point to the prev
					curr->prev->next = curr->next;
				}
				//The node is now detached.	Now deallocate it.
				free( curr );
				curr = NULL;
				guiMemoryNodes--;
				return;
			}
			curr = curr->next;
		}
	}
}

PTR	MemReallocXDebug( PTR ptr, UINT32 size, const STR8 szCodeString, INT32 iLineNum, void *pSpecial )
{
	MEMORY_NODE *curr;
	PTR	ptrNew;
	UINT16 usLength;
	CHAR8 str[70];
	STR8 pStr;

	if( !ptr && size )
	{
		return MemAllocXDebug( size, szCodeString, iLineNum, pSpecial );
	}

	curr = gpMemoryHead;
	while( curr )
	{
		if( curr->pBlock == ptr )
		{
			// Note that the ptr changes to ptrNew...
			if( !pSpecial )
			{
				ptrNew = realloc( ptr, size );
			}
			else
			{
				ptrNew = pSpecial;
			}

			if( ptrNew )
			{
				curr->pBlock = ptrNew;
				curr->uiSize = size;

				free( curr->pCode );

				//record the code location of the calling creating function.
				pStr = strrchr( szCodeString, '\\' );
				pStr++;
				sprintf( str, "%s -- line(%d)", pStr, iLineNum );
				usLength = strlen( str ) + 1;
				curr->pCode = (UINT8*)malloc( usLength );
				memset( curr->pCode, 0, usLength );
				strcpy( (STR8)curr->pCode, str );
			}
			else
			{
				ptr = ptr;
			}
			return ptrNew;
		}
		curr = curr->next;
	}
	return 0;
}

typedef struct DUMPFILENAME
{
	UINT8 str[70];
}DUMPFILENAME;

void DumpMemoryInfoIntoFile( CHAR8 *filename, BOOLEAN fAppend )
{
	MEMORY_NODE *curr;
	FILE *fp;
	DUMPFILENAME *pCode;
	UINT32 *puiCounter, *puiSize;
	CHAR8 tempCode[ 70 ];
	UINT32 i, uiUniqueID, uiTotalKbWasted = 0, uiBytesRemainder = 0;
	BOOLEAN fFound;

	if( fAppend )
	{
		fp = fopen( filename, "a" );
	}
	else
	{
		fp = fopen( filename, "w" );
	}
	Assert( fp );

	if( !guiMemoryNodes )
	{
		fprintf( fp, "NO MEMORY LEAKS DETECTED!	CONGRATULATIONS!\n" );
		fclose( fp );
		return;
	}

	//Allocate enough strings and counters for each node.
	pCode = (DUMPFILENAME*)malloc( sizeof( DUMPFILENAME ) * guiMemoryNodes );
	memset( pCode, 0, sizeof( DUMPFILENAME ) * guiMemoryNodes );
	puiSize = (UINT32*)malloc( 4 * guiMemoryNodes );
	memset( puiSize, 0, 4 * guiMemoryNodes );
	puiCounter = (UINT32*)malloc( 4 * guiMemoryNodes );
	memset( puiCounter, 0, 4 * guiMemoryNodes );

	//Loop through the list and record every unique filename and count them
	uiUniqueID = 0;
	curr = gpMemoryHead;
	while( curr )
	{
		strcpy( tempCode, (CHAR8*)curr->pCode );
		fFound = FALSE;
		for( i = 0; i < uiUniqueID; i++ )
		{
			if( !_stricmp( tempCode, (CHAR8*)pCode[i].str ) )
			{ //same string
				fFound = TRUE;
				(puiCounter[ i ])++;
				(puiSize[ i ]) += curr->uiSize;
				break;
			}
		}
		if( !fFound )
		{
			strcpy( (CHAR8*)pCode[i].str, tempCode );
			(puiSize[ i ]) += curr->uiSize;
			(puiCounter[ i ])++;
			uiUniqueID++;
		}
		curr = curr->next;
	}

	//Now dump the info.
	fprintf( fp, "--------------------------------------------------------------------------------\n" );
	fprintf( fp, "%d unique memory allocation locations exist in %d memory nodes\n", uiUniqueID, guiMemoryNodes );
	fprintf( fp, "--------------------------------------------------------------------------------\n" );
	for( i = 0; i < uiUniqueID; i++ )
	{
		fprintf( fp, "%d occurrences of %s (total size %d bytes)\n", puiCounter[i], pCode[i].str, puiSize[i] );
		uiBytesRemainder += puiSize[i];
		if( uiBytesRemainder >= 1024 )
		{
			uiTotalKbWasted += uiBytesRemainder/1024;
			uiBytesRemainder %= 1024;
		}
	}
	fprintf( fp, "--------------------------------------------------------------------------------\n" );
	fprintf( fp, "%dKB of memory total wasn't cleaned up!\n", uiTotalKbWasted );
	fprintf( fp, "--------------------------------------------------------------------------------\n" );

	fclose( fp );

	//Free all memory associated with this operation.
	free( pCode );
	free( puiCounter );
	free( puiSize );
}

BOOLEAN _AddAndRecordMemAlloc( UINT32 size, UINT32 uiLineNum, UINT8 *pSourceFile )
{
	return 0;
}

#endif
