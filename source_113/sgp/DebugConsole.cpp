// ============================================================================
// DebugConsole.cpp  (SDL3 migration diagnostics)
// See DebugConsole.h for the API and ini keys.
// ============================================================================

#include "DebugConsole.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>

#ifdef _DEBUG
#include <crtdbg.h>
#endif

// ----------------------------------------------------------------------------
// Module state
// ----------------------------------------------------------------------------

static FILE* g_LogFile    = NULL;   // debug_console.log (exe dir == gamedir)
static int   g_Level      = 0;      // verbosity read from the ini
static int   g_Enabled    = 0;      // master switch from the ini (file logging gate)
static int   g_ConsoleOn  = 0;      // AllocConsole attached? affects only the window, NOT the log
static DWORD g_StartTicks = 0;      // process-relative time base for markers
static CRITICAL_SECTION g_CS;       // WinMain is single-threaded, but be safe

// Performance controls. The log used to flush (unbuffered!) on every single
// line and mirror every line to the console window. With per-frame markers on
// a paused game that is 3+ write syscalls per frame for nothing, so the file
// is now block-buffered and only low-level markers reach the console.
static char     g_LogBuffer[64 * 1024];
static int      g_MirrorLevel    = 1;    // console window mirror: only level <= this
static int      g_FlushPending   = 0;    // lines since last flush
static int      g_FlushEvery     = 128;  // block-flush cadence (crash handlers force a flush)

// Zero-allocation RLE deduplication for consecutive identical log lines.
static char     g_LastMsg[2048]  = { 0 };
static int      g_LastLevel      = -1;
static unsigned g_RepeatCount    = 0;
static unsigned g_LastRepeatMs   = 0;
static unsigned g_LastFlushMs    = 0;
static const unsigned kMaxSuppressedRun = 1000;

// Heap instrumentation state (see header).
static int   g_HeapCheckEnabled = 0; // ini DEBUG_HEAP_CHECK
static int   g_HeapStrictAllowed = 0; // ini DEBUG_HEAP_STRICT (single-threaded only!)
static int   g_HeapStrictDepth  = 0; // nested strict windows
static int   g_ReportHookOn     = 0;
static int   g_hHeapReportFile  = -1; // CRT report sink (heap_report.log)

#ifdef _DEBUG
static int __cdecl DebugConsole_CrtReportHook(int nReportType, char* szMessage, int* pnReturnValue);
#endif

// ----------------------------------------------------------------------------
// Tiny ini helper: find  DEBUG_X = value  inside  [Ja2 Settings]  section of gamedir/Ja2.ini
// Plain C on purpose: this runs before ANY game system (files/VFS/logging) exists.
// The ini is looked up next to the executable (same folder as the exe copy).
// ----------------------------------------------------------------------------

static void GetExeDir(char* aBuf, size_t aBufSize)
{
	aBuf[0] = 0;
	DWORD n = GetModuleFileNameA(NULL, aBuf, (DWORD)aBufSize);
	if (n == 0 || n >= aBufSize)
	{
		aBuf[0] = 0;
		return;
	}
	// strip trailing "\\file.exe"
	char* slash = strrchr(aBuf, '\\');
	if (slash)
		*slash = 0;
}

static int IniReadBool(const char* aKey, int aDefault)
{
	char exeDir[MAX_PATH];
	GetExeDir(exeDir, sizeof(exeDir));

	char iniPath[MAX_PATH];
	_snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%s\\Ja2.ini", exeDir);

	FILE* f = fopen(iniPath, "rt");
	if (!f)
		return aDefault;

	char line[1024];
	int  inSettingsSection = 0;
	int  result            = aDefault;

	while (fgets(line, sizeof(line), f))
	{
		// strip trailing newline
		size_t len = strlen(line);
		while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
			line[--len] = 0;

		// track which section we are in
		const char* p = line;
		while (*p == ' ' || *p == '\t') ++p;

		if (*p == '[')
		{
			inSettingsSection = (_strnicmp(p, "[Ja2 Settings]", 14) == 0);
			continue;
		}
		if (!inSettingsSection)
			continue;

		// skip comments / blank lines
		if (*p == ';' || *p == '#' || *p == 0)
			continue;

		// find '=' inside the line
		const char* eq = strchr(p, '=');
		if (!eq)
			continue;

		// trim key
		char key[128];
		size_t keyLen = (size_t)(eq - p);
		if (keyLen >= sizeof(key)) keyLen = sizeof(key) - 1;
		memcpy(key, p, keyLen);
		key[keyLen] = 0;
		// trim key whitespace
		while (keyLen > 0 && (key[keyLen-1] == ' ' || key[keyLen-1] == '\t'))
			key[--keyLen] = 0;

		if (_stricmp(key, aKey) != 0)
			continue;

		// trim value
		const char* v = eq + 1;
		while (*v == ' ' || *v == '\t') ++v;

		if (_stricmp(v, "TRUE") == 0 || _stricmp(v, "1") == 0)
			result = 1;
		else if (_stricmp(v, "FALSE") == 0 || _stricmp(v, "0") == 0)
			result = 0;
		else
			result = atoi(v);
		break;
	}

	fclose(f);
	return result;
}

static int IniReadInt(const char* aKey, int aDefault)
{
	char exeDir[MAX_PATH];
	GetExeDir(exeDir, sizeof(exeDir));

	char iniPath[MAX_PATH];
	_snprintf_s(iniPath, sizeof(iniPath), _TRUNCATE, "%s\\Ja2.ini", exeDir);

	FILE* f = fopen(iniPath, "rt");
	if (!f)
		return aDefault;

	char line[1024];
	int  inSettingsSection = 0;
	int  result            = aDefault;

	while (fgets(line, sizeof(line), f))
	{
		size_t len = strlen(line);
		while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
			line[--len] = 0;

		const char* p = line;
		while (*p == ' ' || *p == '\t') ++p;

		if (*p == '[')
		{
			inSettingsSection = (_strnicmp(p, "[Ja2 Settings]", 14) == 0);
			continue;
		}
		if (!inSettingsSection)
			continue;

		if (*p == ';' || *p == '#' || *p == 0)
			continue;

		const char* eq = strchr(p, '=');
		if (!eq)
			continue;

		char key[128];
		size_t keyLen = (size_t)(eq - p);
		if (keyLen >= sizeof(key)) keyLen = sizeof(key) - 1;
		memcpy(key, p, keyLen);
		key[keyLen] = 0;
		while (keyLen > 0 && (key[keyLen-1] == ' ' || key[keyLen-1] == '\t'))
			key[--keyLen] = 0;

		if (_stricmp(key, aKey) != 0)
			continue;

		result = atoi(eq + 1);
		break;
	}

	fclose(f);
	return result;
}

// ----------------------------------------------------------------------------
// Public API
// ----------------------------------------------------------------------------

void DebugConsole_Init(void)
{
	// Static-name collision guard: putenv/atexit style. We only ever init once.
	static int s_wasInit = 0;
	if (s_wasInit)
		return;
	s_wasInit = 1;

	InitializeCriticalSection(&g_CS);
	g_StartTicks = GetTickCount();

	// 1) Master switch. Default OFF: a polished/retail build must not create the file either.
	g_Enabled = IniReadBool("DEBUG_CONSOLE", 0);
	if (!g_Enabled)
		return;

	// 2) Verbosity: 0 = key steps only, 2 = everything (sensible default for migration work).
	g_Level = IniReadInt("DEBUG_CONSOLE_LEVEL", 2);

	// Per-frame markers are pure overhead unless someone is actively chasing a
	// present-path bug: default the console mirror to level 1 and honour the ini.
	g_MirrorLevel      = IniReadInt("DEBUG_CONSOLE_MIRROR_LEVEL", 1);
	g_FlushEvery       = IniReadInt("DEBUG_CONSOLE_FLUSH_EVERY", 128);
	if (g_FlushEvery < 1) g_FlushEvery = 1;
	g_HeapCheckEnabled = IniReadBool("DEBUG_HEAP_CHECK", 0);
	g_HeapStrictAllowed = IniReadBool("DEBUG_HEAP_STRICT", 0);

	// 3) Mirror file FIRST, unconditionally w.r.t. the console window. The file IS the
	//    primary diagnostics: The SDL3 migration must be debuggable even if no console
	//    window can be created (e.g. started from a console that is already attached, or
	//    an exotic display mode). The window is a convenience mirror only.
	char exeDir[MAX_PATH];
	GetExeDir(exeDir, sizeof(exeDir));
	char logPath[MAX_PATH];
	_snprintf_s(logPath, sizeof(logPath), _TRUNCATE, "%s\\debug_console.log", exeDir);
	g_LogFile = fopen(logPath, "w");
	if (g_LogFile)
	{
		// Block-buffered: an unbuffered log costs one write syscall per marker,
		// which on a paused tactical frame is several writes per frame. Crash and
		// termination handlers call DebugConsole_Flush() so nothing is lost.
		setvbuf(g_LogFile, g_LogBuffer, _IOFBF, sizeof(g_LogBuffer));
	}

	// 4) Attach a real console to this GUI app and point CRT streams at it.
	//    Failure here must NOT kill the log file above (that's the whole point).
	if (AllocConsole())
	{
		g_ConsoleOn = 1;
		SetConsoleTitleA("JA2 1.13 - Debug Console (SDL3 migration)");

		// Redirect C stdout/stderr to the new CONOUT$ handle.
		FILE* ignored_stdout = NULL;
		FILE* ignored_stderr = NULL;
		freopen_s(&ignored_stdout, "CONOUT$", "w", stdout);
		freopen_s(&ignored_stderr, "CONOUT$", "w", stderr);
	}

	DebugConsole_Log(0, "[BOOT] DebugConsole attached (level=%d, console=%d)",
		g_Level, g_ConsoleOn);
	DebugConsole_Flush();
}

// Emit buffered repeat summary while g_CS is held.
static void FlushRepeatedLocked(void)
{
	if (g_RepeatCount == 0 || !g_LogFile)
		return;

	fprintf(g_LogFile, "[+%8u][L%d] ... (previous line repeated %u more time(s))\n",
		g_LastRepeatMs, g_LastLevel, g_RepeatCount);

	if (g_ConsoleOn && stdout && g_LastLevel <= g_MirrorLevel)
	{
		fprintf(stdout, "[+%8u][L%d] ... (previous line repeated %u more time(s))\n",
			g_LastRepeatMs, g_LastLevel, g_RepeatCount);
	}

	++g_FlushPending;
	g_RepeatCount = 0;
}

void DebugConsole_Shutdown(void)
{
	DebugConsole_Flush();

#ifdef _DEBUG
	if (g_ReportHookOn)
	{
		_CrtSetReportHook2(_CRT_RPTHOOK_REMOVE, DebugConsole_CrtReportHook);
		g_ReportHookOn = 0;
	}
	if (g_hHeapReportFile != -1)
	{
		_close(g_hHeapReportFile);
		g_hHeapReportFile = -1;
	}
#endif

	if (g_LogFile)
	{
		fclose(g_LogFile);
		g_LogFile = NULL;
	}
	g_Enabled = 0;
	g_LastMsg[0] = 0;
	g_LastLevel = -1;
	g_RepeatCount = 0;
	DeleteCriticalSection(&g_CS);
}

int DebugConsole_Enabled(void)
{
	return g_Enabled;
}

int DebugConsole_Level(void)
{
	return g_Level;
}

int DebugConsole_HeapCheck(void)
{
#ifdef _DEBUG
	// _CrtCheckMemory() walks the heap structures; if one of them is already
	// smashed, it faults instead of returning FALSE. Swallow that fault: a
	// checkpoint must report "bad", not kill the process with the very check
	// that was supposed to diagnose it.
	__try
	{
		return _CrtCheckMemory() ? 1 : 0;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return 0;
	}
#else
	return -1;
#endif
}

int DebugConsole_HeapCheckEnabled(void)
{
	return (g_Enabled && (g_HeapCheckEnabled || g_HeapStrictDepth > 0)) ? 1 : 0;
}

void DebugConsole_Flush(void)
{
	if (!g_LogFile)
		return;

	EnterCriticalSection(&g_CS);
	FlushRepeatedLocked();
	fflush(g_LogFile);
	if (g_ConsoleOn && stdout)
		fflush(stdout);
	g_FlushPending = 0;
#ifdef _DEBUG
	if (g_hHeapReportFile != -1)
		_commit(g_hHeapReportFile);
#endif
	LeaveCriticalSection(&g_CS);
}

#ifdef _DEBUG
// Report hook: keep a timestamped one-liner in the main log and let the CRT
// write its own detailed heap report (damaged block owner file:line + hex
// dump) into heap_report.log through the report file handle installed below.
static int __cdecl DebugConsole_CrtReportHook(int nReportType, char* szMessage, int* pnReturnValue)
{
	if (pnReturnValue)
		*pnReturnValue = 0;

	if (szMessage)
		DebugConsole_Log(0, "[CRT] report type=%d: %s", nReportType, szMessage);

	return FALSE;
}
#endif

void DebugConsole_HeapStrictBegin(const char* tag)
{
#ifdef _DEBUG
	// Hard gate: see the header. The CRT full-walk is both catastrophically
	// slow and unsafe in this multithreaded build, so it stays off unless the
	// ini explicitly asks for it.
	if (!g_Enabled || !g_HeapStrictAllowed)
		return;

	if (g_HeapStrictDepth++ > 0)
		return;

	if (!g_ReportHookOn)
	{
		_CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, DebugConsole_CrtReportHook);
		g_ReportHookOn = 1;
	}

	if (g_hHeapReportFile == -1)
	{
		char exeDir[MAX_PATH];
		GetExeDir(exeDir, sizeof(exeDir));
		char rptPath[MAX_PATH];
		_snprintf_s(rptPath, sizeof(rptPath), _TRUNCATE, "%s\\heap_report.log", exeDir);

		int fh = _sopen(rptPath, _O_CREAT | _O_WRONLY | _O_APPEND, _SH_DENYWR, _S_IREAD | _S_IWRITE);
		if (fh != -1)
		{
			g_hHeapReportFile = fh;
			// Route every CRT report class into that file so no modal window can
			// block an unattended run and so the full block dump survives.
			_CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
			_CrtSetReportFile(_CRT_WARN, (_HFILE)(intptr_t)fh);
			_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
			_CrtSetReportFile(_CRT_ERROR, (_HFILE)(intptr_t)fh);
			_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
			_CrtSetReportFile(_CRT_ASSERT, (_HFILE)(intptr_t)fh);
		}
	}

	// Verify what is already in the heap before the suspect window runs.
	const int iPre = DebugConsole_HeapCheck();

	_CrtSetDbgFlag(_CrtSetDbgFlag(_CRTDBG_REPORT_FLAG) | _CRTDBG_CHECK_ALWAYS_DF);

	DebugConsole_Log(0, "[HEAPSTRICT] begin: %s (pre-check=%d)", tag ? tag : "?", iPre);
#else
	(void)tag;
#endif
}

void DebugConsole_HeapStrictEnd(const char* tag)
{
#ifdef _DEBUG
	if (!g_Enabled)
		return;

	if (g_HeapStrictDepth <= 0)
		return;

	if (--g_HeapStrictDepth > 0)
		return;

	const int iPost = DebugConsole_HeapCheck();
	_CrtSetDbgFlag(_CrtSetDbgFlag(_CRTDBG_REPORT_FLAG) & ~_CRTDBG_CHECK_ALWAYS_DF);

	DebugConsole_Log(0, "[HEAPSTRICT] end: %s (post-check=%d)", tag ? tag : "?", iPost);
#else
	(void)tag;
#endif
}

void DebugConsole_Log(int level, const char* fmt, ...)
{
	// The FILE is the source of truth when the console window is unavailable
	// (the SDL3 migration scenario!). Only the master switch stops it.
	if (!g_Enabled || !g_LogFile || !fmt)
		return;

	char buf[2048];

	// process-relative ms timestamp
	unsigned ms = (unsigned)(GetTickCount() - g_StartTicks);

	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	buf[sizeof(buf) - 1] = 0;

	EnterCriticalSection(&g_CS);

	if (g_LastLevel == level && strcmp(buf, g_LastMsg) == 0)
	{
		++g_RepeatCount;
		g_LastRepeatMs = ms;
		if (g_RepeatCount >= kMaxSuppressedRun)
		{
			FlushRepeatedLocked();
			if (g_FlushPending >= g_FlushEvery)
			{
				fflush(g_LogFile);
				g_FlushPending = 0;
				if (g_ConsoleOn && stdout)
					fflush(stdout);
			}
		}
		LeaveCriticalSection(&g_CS);
		return;
	}

	FlushRepeatedLocked();
	memcpy(g_LastMsg, buf, sizeof(g_LastMsg));
	g_LastLevel = level;

	// always to the mirror file
	fprintf(g_LogFile, "[+%8u][L%d] %s\n", ms, level, buf);

	// Mirror the console window only for low-level markers: duplicating every
	// per-frame line to a redirected CONOUT$ doubles the syscall cost for zero
	// diagnostic value.
	if (g_ConsoleOn && stdout && level <= g_MirrorLevel)
		fprintf(stdout, "[+%8u][L%d] %s\n", ms, level, buf);

	// Flush immediately on level-0 lifecycle/error markers or at least every 500ms / g_FlushEvery lines
	// so startup breadcrumbs and pre-hang diagnostics are never stranded in the 64KB stdio buffer.
	if (level == 0 || ++g_FlushPending >= g_FlushEvery || (ms - g_LastFlushMs) >= 500u)
	{
		fflush(g_LogFile);
		g_FlushPending = 0;
		g_LastFlushMs = ms;
		if (g_ConsoleOn && stdout)
			fflush(stdout);
	}

	LeaveCriticalSection(&g_CS);
}
