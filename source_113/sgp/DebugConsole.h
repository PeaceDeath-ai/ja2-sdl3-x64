#ifndef SGP_DEBUGCONSOLE_H
#define SGP_DEBUGCONSOLE_H

// ============================================================================
// DebugConsole  (SDL3 migration diagnostics)
// ----------------------------------------------------------------------------
// This module exists ONLY for the render rework: it opens a real OS console
// (AllocConsole) and mirrors every DBGC() marker to it AND to a file
// `debug_console.log` written next to the executable (CWD at launch).
//
// Toggle:  gamedir/Ja2.ini  [Ja2 Settings]
//   DEBUG_CONSOLE       = TRUE | FALSE   (master switch, default FALSE)
//   DEBUG_CONSOLE_LEVEL = 0 | 1 | 2       (verbosity, default 2)
//
// IMPORTANT: the FILE (debug_console.log next to the exe = gamedir) is the
// primary sink and works whether or not AllocConsole manages to open a window.
// This is deliberate: rendering now goes through SDL3, so the console window must not be
// a dependency for diagnosing a missing picture.
// The window is only a live mirror; the file is the truth.
//
// Level semantics (see PLAN.md, section "Маркеры"):
//   0 - key lifecycle steps (WinMain, all Init*, first frame, EnterSector)
//   1 - subsystem sub-steps (surface create, flip/present, blit) + level 0
//   2 - everything, incl. per-frame present breadcrumbs (only every N frames)
//
// Do NOT gate the calls with #ifdefs at call sites: the functions themselves
// are no-ops when the flag is off, so the markers stay in the code permanently
// and are controlled from the ini alone.
// ============================================================================

#ifdef __cplusplus
extern "C" {
#endif

// Call as the very first line of WinMain, before ANY other game code runs.
void DebugConsole_Init(void);

// Optional explicit shutdown (called from DbgShutdown / SGPExit path if needed).
void DebugConsole_Shutdown(void);

// TRUE once an OS console is attached and both console + file are writable.
int DebugConsole_Enabled(void);

// Current verbosity as read from the ini.
int DebugConsole_Level(void);

// Core logging: printf-style, no trailing newline needed (added internally).
void DebugConsole_Log(int level, const char* fmt, ...);

// Push buffered log lines out to disk. Called by crash/termination handlers so
// an abort never eats the last few KB that explain it.
void DebugConsole_Flush(void);

// Heap integrity probe (debug CRT only). Returns 1 = OK, 0 = corrupted,
// -1 = not available (release). THIS IS EXPENSIVE: it walks the whole heap.
// Never call it from a per-frame path without the throttle below.
int DebugConsole_HeapCheck(void);

// TRUE when heap checkpoints are enabled from the ini (DEBUG_HEAP_CHECK=TRUE)
// or a strict window is currently open. DBG_HEAP is a no-op otherwise.
int DebugConsole_HeapCheckEnabled(void);

// Strict CRT heap validation for a narrow window of code:
//   _CRTDBG_CHECK_ALWAYS_DF makes the debug CRT verify the heap on EVERY
//   allocation/free, so an out-of-bounds write is reported on the next heap
//   operation instead of hundreds of frames later. Reports (with the owning
//   file:line of the damaged block) land in gamedir/heap_report.log and a
//   short marker is mirrored into debug_console.log.
//
//   DISABLED BY DEFAULT AND MUST STAY THAT WAY FOR NORMAL RUNS:
//     - it is O(heap) per allocation, so an ETRLE image load takes tens of
//       seconds and the game appears to freeze while the audio thread keeps
//       playing (the clock then catches up in a burst);
//     - this application is MULTITHREADED (SDL_GPU/D3D12, audio). The CRT
//       walk sees the heap mid-mutation from another thread, trips over an
//       "inconsistent" structure and aborts WITHOUT a report, which produces
//       random death sites that look like data corruption.
//   Enable it only for a single-threaded repro via DEBUG_HEAP_STRICT = TRUE.
void DebugConsole_HeapStrictBegin(const char* tag);
void DebugConsole_HeapStrictEnd(const char* tag);

#ifdef __cplusplus
}
#endif

// Minimal overhead wrapper: checks the flag/level before formatting.
#define DBGC(level, ...)                                             \
	do {                                                              \
		if (DebugConsole_Enabled() && (level) <= DebugConsole_Level()) \
			DebugConsole_Log((level), __VA_ARGS__);                   \
	} while (0)

// Heap integrity checkpoint: logs "heap tag = OK/BAD". Only active when
// DEBUG_HEAP_CHECK is on or a strict window is open - it is far too expensive
// to run unconditionally (full heap walk).
#define DBG_HEAP(tag)                                                 \
	do {                                                              \
		if (DebugConsole_Enabled() && DebugConsole_HeapCheckEnabled()) \
			DebugConsole_Log(0, "[HEAP] %s = %d", (tag), DebugConsole_HeapCheck()); \
	} while (0)

#endif // SGP_DEBUGCONSOLE_H