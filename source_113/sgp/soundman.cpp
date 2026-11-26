/*********************************************************************************
* SGP Digital Sound Module
*
*		This module handles the playing of digital samples, preloaded or streamed.
*
* Derek Beland, May 28, 1997
*
*********************************************************************************/
	#include <stdio.h>
	#include <string.h>
	#include <stdlib.h>
	#include "soundman.h"
	#include "FileMan.h"
	#include "DEBUG.H"
	#include "DebugConsole.h"
	#include "MemMan.h"
	#include "random.h"
	#include "fmod.h"
	#include <SDL3/SDL_audio.h>
	#include "sgp_logger.h"
	// sevenfm
	#include "message.h"
	#include "Sound Control.h"
	//#include "english.h"
	//#include "input.h"
	#include <ctime>
	#include <chrono>

namespace {
STR8 FMOD_ErrorString(int errcode)
{
	switch (errcode)
	{
		case FMOD_ERR_NONE:				return "No errors";
		case FMOD_ERR_BUSY:				return "Cannot call this command after FSOUND_Init.	Call FSOUND_Close first.";
		case FMOD_ERR_UNINITIALIZED:	return "This command failed because FSOUND_Init was not called";
		case FMOD_ERR_PLAY:				return "Playing the sound failed.";
		case FMOD_ERR_INIT:				return "Error initializing output device.";
		case FMOD_ERR_ALLOCATED:		return "The output device is already in use and cannot be reused.";
		case FMOD_ERR_OUTPUT_FORMAT:	return "Soundcard does not support the features needed for this soundsystem (16bit stereo output)";
		case FMOD_ERR_COOPERATIVELEVEL:	return "Error setting cooperative level for hardware.";
		case FMOD_ERR_CREATEBUFFER:		return "Error creating hardware sound buffer.";
		case FMOD_ERR_FILE_NOTFOUND:	return "File not found";
		case FMOD_ERR_FILE_FORMAT:		return "Unknown file format";
		case FMOD_ERR_FILE_BAD:			return "Error loading file";
		case FMOD_ERR_MEMORY:			return "Not enough memory ";
		case FMOD_ERR_VERSION:			return "The version number of this file format is not supported";
		case FMOD_ERR_INVALID_PARAM:	return "An invalid parameter was passed to this function";
		case FMOD_ERR_NO_EAX:			return "Tried to use an EAX command on a non EAX enabled channel or output.";
		case FMOD_ERR_CHANNEL_ALLOC:	return "Failed to allocate a new channel";
		case FMOD_ERR_RECORD:			return "Recording not supported on this device";
		case FMOD_ERR_MEDIAPLAYER:		return "Required Mediaplayer codec is not installed";

		default :						return "Unknown error";
	};
}
}

// Uncomment this to disable the startup of sound hardware
//#define SOUND_DISABLE

// global settings
#define		SOUND_MAX_CACHED		128						// number of cache slots

// sevenfm: increased number of channels
#define		SOUND_MAX_CHANNELS		128

// default memory limit
#define		SOUND_DEFAULT_MEMORY	(8048*1024)

// size for sample to be double-buffered
#define		SOUND_DEFAULT_THRESH	(256*8024)

// playing/random value to indicate default
#define		SOUND_PARMS_DEFAULT		0xffffffff

// Sound status flags
#define		SOUND_CALLBACK			0x00000008

// Max volume
#define	 MAX_VOLUME	(127)

// Initialization parameters
#define AUDIO_BUFFER_LEN	100
#define STREAM_BUFFER_LEN	100

// Lesh modifications
// Sound debug

CHAR8 SndDebugFileName[]="sound.log";
FILE *SndDebug;

// Debug logging
void SoundLog(CHAR8 *strMessage);

// Cache system
BOOLEAN		SoundInitCache(void);
BOOLEAN		SoundShutdownCache(void);
UINT32		SoundLoadSample(STR pFilename);
UINT32		SoundFreeSample(STR pFilename);
UINT32		SoundGetCached(STR pFilename);
UINT32		SoundLoadDisk(STR pFilename);
BOOLEAN		SoundCleanCache(void);
UINT32		SoundFreeSampleIndex(UINT32 uiSample);

// Low level
// Init, de-init
BOOLEAN		SoundInitHardware(void);
BOOLEAN		SoundShutdownHardware(void);

// Playing
UINT32		SoundStartSample(UINT32 uiSample, UINT32 uiChannel, SOUNDPARMS *pParms);
UINT32		SoundStartStream(STR pFilename, UINT32 uiChannel, SOUNDPARMS *pParms);
UINT32		SoundStartStreamFromBuffer(const void *soundData, UINT32 size, UINT32 channel, SOUNDPARMS *params, const char *name);
UINT32		SoundStartOpenedStream(UINT32 uiChannel, SOUNDPARMS *pParms, const char *pName);
BOOLEAN		SoundPlayStreamed(STR pFilename);
UINT32		SoundStartRandom(UINT32 uiSample);
BOOLEAN	 SoundRandomShouldPlay(UINT32 uiSample);

// Stopping
BOOLEAN		SoundStopIndex(UINT32 uiSound);

// Checks
BOOLEAN		SoundSampleIsPlaying(UINT32 uiSample);
BOOLEAN		SoundIndexIsPlaying(UINT32 uiSound);
BOOLEAN	 SoundSampleIsInUse(UINT32 uiSample);

// Volume operations
UINT32		SoundGetVolumeIndex(UINT32 uiChannel);
BOOLEAN		SoundSetVolumeIndex(UINT32 uiChannel, UINT32 uiVolume);

// Cleaning
UINT32		SoundGetEmptySample(void);

// Index, ID, other...
UINT32		SoundGetIndexByID(UINT32 uiSoundID);
UINT32		SoundGetFreeChannel(void);
UINT32		SoundGetUniqueID(void);

// Callbacks
void * F_CALLBACKAPI	SoundFileOpen (const STR8 pName);
void F_CALLBACKAPI		SoundFileClose(void *uiHandle);
INT F_CALLBACKAPI		SoundFileRead (void *pBuffer, INT iSize, void *uiHandle);
INT F_CALLBACKAPI		SoundFileSeek (void *uiHandle, INT iPos, signed char cMode);
INT F_CALLBACKAPI		SoundFileTell (void *uiHandle);

// Global variables
UINT32		guiSoundDefaultVolume = 127;
UINT32		guiSoundMemoryLimit=SOUND_DEFAULT_MEMORY;		// Maximum memory used for sounds
UINT32		guiSoundMemoryUsed=0;							// Memory currently in use
UINT32		guiSoundCacheThreshold=SOUND_DEFAULT_THRESH;	// Double-buffered threshold

BOOLEAN	 hSoundDriver;		// Sound driver ready ?
BOOLEAN		fDirectSound=TRUE;	// Using Direct Sound

// Local module variables
BOOLEAN		fSoundSystemInit=FALSE;		// Startup called T/F
BOOLEAN		gfEnableStartup=TRUE;		// Allow hardware to starup

// SDL3 audio device (replaces FMOD)
static SDL_AudioDeviceID g_SDL3AudioDevice = 0;

// Struct definition for sample slots in the cache
//		Holds the regular sample data, as well as the
//		data for the random samples

typedef struct {
				CHAR8		pName[128];						// Sample path
				UINT32		uiSize;							// Sample size
				UINT32		uiFlags;						// Status flags
				PTR			pData;							// Pointer to loaded sample
				UINT32		uiCacheHits;					// Cache hits for this sample

				UINT32		uiTimeNext;						// Random sound data
				UINT32		uiTimeMin, uiTimeMax;
				UINT32		uiVolMin, uiVolMax;
				UINT32		uiPanMin, uiPanMax;
				UINT32		uiPriority;					 // Priority
				UINT32		uiInstances;					// Instances of sample sounding at this moment
				UINT32		uiMaxInstances;				 // Max allowable instances of sample
				} SAMPLETAG;

// Structure definition for slots in the sound output
//		These are used for both the cached and double-buffered
//		streams
typedef struct {
				UINT32			uiSample;		// Sample slot in cache
				SDL_AudioStream*	hStream;		// SDL3 audio stream
				UINT32		 uiFMODChannel;	// Cached volume (0-127) for SDL3
				UINT32			uiFlags;		// Sample flags
				UINT32			uiSoundID;		// Sound unique ID
				UINT32			uiPriority;	 // Priority
				void			(*EOSCallback)(void *);
				void			*pCallbackData;
				UINT32			uiTimeStamp;	// Time stamp
				BOOLEAN			fLooping;		// Loop flag
				BOOLEAN			fStopAtZero;	// Stop at zero volume
				UINT32			uiFadeVolume;
				UINT32			uiFadeRate;
				UINT32			uiFadeTime;
				HWFILE			hStreamFile;		// Open handle for chunked WAV streaming (0 = memory/cached)
				UINT32			uiStreamDataOffset;
				UINT32			uiStreamDataSize;
				UINT32			uiStreamBytesFed;
				UINT32			uiStreamLoopsLeft;
				UINT32			uiStreamTargetQueued;
				} SOUNDTAG;

// Sample cache list for files loaded
SAMPLETAG	pSampleList[SOUND_MAX_CACHED];
// Sound channel list for output channels
SOUNDTAG	pSoundList[SOUND_MAX_CHANNELS];

//*******************************************************************************
// High Level Interface
//*******************************************************************************

//*******************************************************************************
// SoundEnableSound
//
//	Allows or disallows the startup of the sound hardware.
//
//	Returns:	Nothing.
//
//*******************************************************************************
void SoundEnableSound(BOOLEAN fEnable)
{
	gfEnableStartup=fEnable;
}

//*******************************************************************************
// SoundGetDriverHandle
//
//	Returns:	Pointer to the system level output device module.
//
//*******************************************************************************
void *SoundGetDriverHandle( void )
{
	// SDL3 audio has no legacy output device handle to expose
	return(NULL);
}

//*******************************************************************************
// InitializeSoundManager
//
//	Zeros out the structs for the system info, and initializes the cache.
//
//	Returns:	TRUE always
//
//*******************************************************************************
BOOLEAN InitializeSoundManager(void)
{
	UINT32 uiCount;


	if(fSoundSystemInit)
	{
		SoundLog("Reopening JA2 sound manager");
		ShutdownSoundManager();
	}
	else
		SoundLog("Initialising JA2 sound manager");

	SoundLog((CHAR8 *)String("	Using %d channels", SOUND_MAX_CHANNELS));

	for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
	{
		memset(&pSoundList[uiCount], 0, sizeof(SOUNDTAG));
	}

	// Setup callbacks
	FSOUND_File_SetCallbacks(SoundFileOpen, SoundFileClose, SoundFileRead, SoundFileSeek, SoundFileTell);

#ifndef SOUND_DISABLE
	if(gfEnableStartup && SoundInitHardware())
		fSoundSystemInit=TRUE;
#endif

	SoundInitCache();

	SoundLog((CHAR8 *)String("	Sound memory limit = %i", SOUND_DEFAULT_MEMORY));
	SoundLog((CHAR8 *)String("	Cache threshold = %i", SOUND_DEFAULT_THRESH));

	guiSoundMemoryLimit=SOUND_DEFAULT_MEMORY;
	guiSoundMemoryUsed=0;
	guiSoundCacheThreshold=SOUND_DEFAULT_THRESH;

	return(TRUE);
}

//*******************************************************************************
// ShutdownSoundManager
//
//		Silences all currently playing sound, deallocates any memory allocated,
//	and releases the sound hardware.
//
//*******************************************************************************
void ShutdownSoundManager(void)
{
	SoundLog("Closing sound system...");

	SoundStopAll();
	SoundShutdownCache();
	SoundShutdownHardware();
	fSoundSystemInit=FALSE;
	SoundLog("JA2 sound manager shutdown");
}

//*******************************************************************************
// SoundPlay
//
//		Starts a sample playing. If the sample is not loaded in the cache, it will
//	be found and loaded. The pParms structure is used to
//	override the attributes of the sample such as playback speed, and to specify
//	a volume. Any entry containing SOUND_PARMS_DEFAULT will be set by the system.
//
//	Returns:	If the sound was started, it returns a sound ID unique to that
//						instance of the sound
//						If an error occured, SOUND_ERROR will be returned
//
//
//	!!Note:	Can no longer play streamed files
//
//*******************************************************************************

std::map<std::string, uint64_t, std::less<>> gSoundMap;

uint64_t TimeMS()
{
	using namespace std::chrono;
	return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

UINT32 SoundPlay(STR pFilename, SOUNDPARMS *pParms)
{
	UINT32 uiSample, uiChannel;

	if (fSoundSystemInit)
	{
		if (!SoundPlayStreamed(pFilename))
		{
			// sevenfm: limit simultaneous sound playing
			if (gGameExternalOptions.fLimitSimultaneousSound)
				//!_KeyDown(SHIFT))
			{
				uint64_t curtime = TimeMS();
				std::string filename(pFilename);

				if (gSoundMap[filename] > curtime)
				{
					return 0;
				}

				// set delay for this sound type
				gSoundMap[filename] = curtime + 50;
			}

			if ((uiSample = SoundLoadSample(pFilename)) != NO_SAMPLE)
			{
				if ((uiChannel = SoundGetFreeChannel()) != SOUND_ERROR)
				{
					return(SoundStartSample(uiSample, uiChannel, pParms));
				}
				else
				{
					SoundLog((CHAR8 *)String("Could not get free channel, uiChannel = %d", uiChannel));
				}
			}
			else
			{
				SoundLog((CHAR8 *)String("Could not load sample, uiSample = %d", uiSample));
			}
		}
		else
		{
			//Trying to play a sound which is bigger then the 'guiSoundCacheThreshold'
			FastDebugMsg(String("SoundPlay: ERROR: Trying to play %s sound is too large to load into cache, use SoundPlayStreamedFile() instead\n", pFilename));

			SoundLog((CHAR8 *)String("SoundPlay: ERROR: Trying to play %s sound is too large to load into cache, use SoundPlayStreamedFile() instead\n", pFilename));
		}
	}
	else
	{
		SoundLog((CHAR8 *)String("SoundSystemInit FALSE"));
	}

	return(SOUND_ERROR);
}

void ResetSoundMap(void)
{
	gSoundMap.clear();
}

//*******************************************************************************
// SoundPlayStreamedFile
//
//		The sample will
//	be played as a double-buffered sample. The pParms structure is used to
//	override the attributes of the sample such as playback speed, and to specify
//	a volume. Any entry containing SOUND_PARMS_DEFAULT will be set by the system.
//
//	Returns:	If the sound was started, it returns a sound ID unique to that
//						instance of the sound
//						If an error occured, SOUND_ERROR will be returned
//
//*******************************************************************************
UINT32	SoundPlayStreamedFile( STR pFilename, SOUNDPARMS *pParms )
{
	UINT32	uiChannel;
	HWFILE	hFile;

	if( fSoundSystemInit )
	{
		if((uiChannel=SoundGetFreeChannel())!=SOUND_ERROR)
		{
			hFile = FileOpen( pFilename, FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE );
			if( !hFile )
			{							
				SoundLog((CHAR8 *)String("	ERROR in SoundPlayStreamedFile():	Couldnt open '%s'", pFilename ) );
				return( SOUND_ERROR );
			}

			UINT32 uiSize = FileGetSize(hFile);
			FileClose(hFile);

			if (uiSize == 0)
				return ( NO_SAMPLE);
			
			return(SoundStartStream( pFilename, uiChannel, pParms));
		}
	}
	return(SOUND_ERROR);
}

//*******************************************************************************
// SoundPlayFromBuffer
//
//		Plays a sound file that the caller already holds in memory, for sound data
//	the game produces itself rather than reads from disk, i.e. smacker video
//	audio. The buffer is not cached and stays the caller's property: it has to
//	remain valid until the sound stops playing.
//
//		pName is only used to identify the sound in the log.
//
//	Returns:	If the sound was started, it returns a sound ID unique to that
//						instance of the sound
//						If an error occured, SOUND_ERROR will be returned
//
//*******************************************************************************
UINT32 SoundPlayFromBuffer(const char *name, const void *soundData, UINT32 size, SOUNDPARMS *params)
{
	if (!fSoundSystemInit)
		return SOUND_ERROR;

	const auto channel = SoundGetFreeChannel();
	if (channel == SOUND_ERROR)
	{
		SoundLog(String("\tERROR in SoundPlayFromBuffer(): no free channel for '%s'", name));
		return SOUND_ERROR;
	}

	return SoundStartStreamFromBuffer(soundData, size, channel, params, name);
}

//*******************************************************************************
// SoundPlayRandom
//
//		Registers a sample to be played randomly within the specified parameters.
//	Parameters are passed in through pParms. Any parameter containing
//	SOUND_PARMS_DEFAULT will be set by the system. Only the uiTimeMin entry may
//	NOT be defaulted.
//
//	* Samples designated "random" are ALWAYS loaded into the cache, and locked
//	in place. They are never double-buffered, and this call will fail if they
//	cannot be loaded. *
//
//	Returns:	If successful, it returns the sample index it is loaded to, else
//						SOUND_ERROR is returned.
//
//*******************************************************************************
UINT32 SoundPlayRandom(STR pFilename, RANDOMPARMS *pParms)
{
	UINT32 uiSample;

	if(fSoundSystemInit)
	{
		if((uiSample=SoundLoadSample(pFilename))!=NO_SAMPLE)
		{
			// Sample loaded - marking slot
			pSampleList[uiSample].uiFlags|=(SAMPLE_RANDOM|SAMPLE_LOCKED);

			// Setup time intervals
			if(pParms->uiTimeMin==SOUND_PARMS_DEFAULT)
				return(SOUND_ERROR);
			else
				pSampleList[uiSample].uiTimeMin=pParms->uiTimeMin;

			if(pParms->uiTimeMax==SOUND_PARMS_DEFAULT)
				pSampleList[uiSample].uiTimeMax=pParms->uiTimeMin;
			else
				pSampleList[uiSample].uiTimeMax=pParms->uiTimeMax;

			// Volume
			if(pParms->uiVolMin==SOUND_PARMS_DEFAULT)
				pSampleList[uiSample].uiVolMin=guiSoundDefaultVolume;
			else
				pSampleList[uiSample].uiVolMin=pParms->uiVolMin;

			if(pParms->uiVolMax==SOUND_PARMS_DEFAULT)
				pSampleList[uiSample].uiVolMax=guiSoundDefaultVolume;
			else
				pSampleList[uiSample].uiVolMax=pParms->uiVolMax;

			// Panning
			if(pParms->uiPanMin==SOUND_PARMS_DEFAULT)
			{
				pSampleList[uiSample].uiPanMin=128;
				pSampleList[uiSample].uiPanMax=128;
			}
			else
			{
				pSampleList[uiSample].uiPanMin=pParms->uiPanMin;
				pSampleList[uiSample].uiPanMax=pParms->uiPanMax;
			}

			// Max instances
			if(pParms->uiMaxInstances==SOUND_PARMS_DEFAULT)
				pSampleList[uiSample].uiMaxInstances=1;
			else
				pSampleList[uiSample].uiMaxInstances=pParms->uiMaxInstances;

			// Priority
			if(pParms->uiPriority==SOUND_PARMS_DEFAULT)
				pSampleList[uiSample].uiPriority=PRIORITY_RANDOM;
			else
				pSampleList[uiSample].uiPriority=pParms->uiPriority;

			pSampleList[uiSample].uiInstances=0;

			// Time stamp
			pSampleList[uiSample].uiTimeNext=GetTickCount()+pSampleList[uiSample].uiTimeMin+Random(pSampleList[uiSample].uiTimeMax-pSampleList[uiSample].uiTimeMin);

			return(uiSample);
		}
		else
		{
			SoundLog((CHAR8 *)String("	ERROR in SoundPlayRandom():	Couldnt open '%s'", pFilename ) );
		}
	}

	return(SOUND_ERROR);
}

//*******************************************************************************
// SoundIsPlaying
//
//		Returns TRUE/FALSE that an instance of a sound is still playing.
//
//*******************************************************************************
BOOLEAN SoundIsPlaying(UINT32 uiSoundID)
{
UINT32 uiSound;

	if(fSoundSystemInit)
	{
		uiSound=SoundGetIndexByID(uiSoundID);
		if(uiSound!=NO_SAMPLE)
		{
			return(SoundIndexIsPlaying(uiSound));
		}
	}

	return(FALSE);
}

//*****************************************************************************************
// SoundIndexIsPlaying
//
// Returns TRUE/FALSE whether a sound channel's sample is currently playing.
//
// Returns BOOLEAN			- TRUE = playing, FALSE = stopped or nothing allocated
//
// UINT32 uiSound			 - Channel number of sound
//
// Created:	2/24/00 Derek Beland
//*****************************************************************************************
static void SoundCloseChannelStreamFile(UINT32 uiChannel)
{
	if (pSoundList[uiChannel].hStreamFile != 0)
	{
		FileClose(pSoundList[uiChannel].hStreamFile);
		pSoundList[uiChannel].hStreamFile = 0;
	}
	pSoundList[uiChannel].uiStreamDataOffset = 0;
	pSoundList[uiChannel].uiStreamDataSize = 0;
	pSoundList[uiChannel].uiStreamBytesFed = 0;
	pSoundList[uiChannel].uiStreamLoopsLeft = 0;
	pSoundList[uiChannel].uiStreamTargetQueued = 0;
}

static void SoundPumpStream(UINT32 uiChannel)
{
	SOUNDTAG& ch = pSoundList[uiChannel];
	if (ch.hStream == NULL || ch.hStreamFile == 0)
		return;

	const int queued = SDL_GetAudioStreamQueued(ch.hStream);
	if (queued < 0 || (UINT32)queued >= ch.uiStreamTargetQueued)
		return;

	// Cap bytes pumped per service tick to keep frame latency smooth on 192kHz WAVs.
	UINT32 uiNeed = ch.uiStreamTargetQueued - (UINT32)queued;
	if (uiNeed > 524288u)
		uiNeed = 524288u;

	UINT8 chunkBuf[65536];
	while (uiNeed > 0 && ch.hStreamFile != 0)
	{
		if (ch.uiStreamBytesFed >= ch.uiStreamDataSize)
		{
			if (ch.fLooping)
			{
				FileSeek(ch.hStreamFile, ch.uiStreamDataOffset, FILE_SEEK_FROM_START);
				ch.uiStreamBytesFed = 0;
			}
			else if (ch.uiStreamLoopsLeft > 1)
			{
				--ch.uiStreamLoopsLeft;
				FileSeek(ch.hStreamFile, ch.uiStreamDataOffset, FILE_SEEK_FROM_START);
				ch.uiStreamBytesFed = 0;
			}
			else
			{
				FileClose(ch.hStreamFile);
				ch.hStreamFile = 0;
				break;
			}
		}

		const UINT32 uiRemainInTrack = ch.uiStreamDataSize - ch.uiStreamBytesFed;
		UINT32 uiToRead = __min(uiNeed, uiRemainInTrack);
		if (uiToRead > sizeof(chunkBuf))
			uiToRead = (UINT32)sizeof(chunkBuf);

		UINT32 uiRead = 0;
		if (!FileRead(ch.hStreamFile, chunkBuf, uiToRead, &uiRead) || uiRead == 0)
		{
			FileClose(ch.hStreamFile);
			ch.hStreamFile = 0;
			break;
		}

		SDL_PutAudioStreamData(ch.hStream, chunkBuf, (int)uiRead);
		ch.uiStreamBytesFed += uiRead;
		uiNeed -= uiRead;
	}
}

static BOOLEAN SoundParsePcmWavHeader(HWFILE hFile, UINT32 uiFileSize,
                                      SDL_AudioSpec* outSpec, UINT32* outDataOffset,
                                      UINT32* outDataSize, UINT32* outBytesPerSec)
{
	if (!hFile || uiFileSize < 44)
		return FALSE;

	FileSeek(hFile, 0, FILE_SEEK_FROM_START);
	UINT8 riff[12];
	UINT32 uiRead = 0;
	if (!FileRead(hFile, riff, 12, &uiRead) || uiRead != 12)
		return FALSE;

	if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0)
		return FALSE;

	BOOLEAN fHaveFmt = FALSE;
	SDL_AudioSpec spec = {};
	UINT32 uiAvgBps = 0;
	UINT32 pos = 12;

	while (pos + 8 <= uiFileSize)
	{
		UINT8 hdr[8];
		FileSeek(hFile, pos, FILE_SEEK_FROM_START);
		if (!FileRead(hFile, hdr, 8, &uiRead) || uiRead != 8)
			return FALSE;

		const UINT32 chunkSize = (UINT32)hdr[4] | ((UINT32)hdr[5] << 8) |
		                         ((UINT32)hdr[6] << 16) | ((UINT32)hdr[7] << 24);
		const UINT32 dataPos = pos + 8;

		if (memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16 && dataPos + 16 <= uiFileSize)
		{
			UINT8 fmt[16];
			if (!FileRead(hFile, fmt, 16, &uiRead) || uiRead != 16)
				return FALSE;

			const UINT16 wFormatTag     = (UINT16)fmt[0] | ((UINT16)fmt[1] << 8);
			const UINT16 nChannels      = (UINT16)fmt[2] | ((UINT16)fmt[3] << 8);
			const UINT32 nSamplesPerSec = (UINT32)fmt[4] | ((UINT32)fmt[5] << 8) | ((UINT32)fmt[6] << 16) | ((UINT32)fmt[7] << 24);
			const UINT32 nAvgBps        = (UINT32)fmt[8] | ((UINT32)fmt[9] << 8) | ((UINT32)fmt[10] << 16) | ((UINT32)fmt[11] << 24);
			const UINT16 wBitsPerSample = (UINT16)fmt[14] | ((UINT16)fmt[15] << 8);

			if (wFormatTag != 1 || nChannels == 0 || nChannels > 8 || nSamplesPerSec == 0)
				return FALSE;

			SDL_AudioFormat sdlFmt = SDL_AUDIO_UNKNOWN;
			if (wBitsPerSample == 8)       sdlFmt = SDL_AUDIO_U8;
			else if (wBitsPerSample == 16) sdlFmt = SDL_AUDIO_S16LE;
			else if (wBitsPerSample == 32) sdlFmt = SDL_AUDIO_S32LE;
			else return FALSE;

			spec.format   = sdlFmt;
			spec.channels = (int)nChannels;
			spec.freq     = (int)nSamplesPerSec;
			uiAvgBps      = (nAvgBps > 0) ? nAvgBps : (nSamplesPerSec * nChannels * (wBitsPerSample / 8));
			fHaveFmt      = TRUE;
		}
		else if (memcmp(hdr, "data", 4) == 0 && fHaveFmt && chunkSize > 0 && dataPos < uiFileSize)
		{
			const UINT32 avail = uiFileSize - dataPos;
			*outSpec        = spec;
			*outDataOffset  = dataPos;
			*outDataSize    = (chunkSize <= avail) ? chunkSize : avail;
			*outBytesPerSec = uiAvgBps;
			return TRUE;
		}

		UINT32 step = chunkSize + (chunkSize & 1u);
		if (dataPos + step < pos + 8) // overflow guard
			return FALSE;
		pos = dataPos + step;
	}

	return FALSE;
}

BOOLEAN SoundIndexIsPlaying(UINT32 uiSound)
{
	if(fSoundSystemInit)
	{
		if( pSoundList[uiSound].hStream!=NULL )
			return(pSoundList[uiSound].hStreamFile != 0 || SDL_GetAudioStreamAvailable(pSoundList[uiSound].hStream) > 0);
	}

	return(FALSE);
}

//*******************************************************************************
// SoundStop
//
//		Stops the playing of a sound instance, if still playing.
//
//	Returns:	TRUE if the sample was actually stopped, FALSE if it could not be
//						found, or was not playing.
//
//*******************************************************************************
BOOLEAN SoundStop(UINT32 uiSoundID)
{
UINT32 uiSound;

	if(fSoundSystemInit)
	{
		if(SoundIsPlaying(uiSoundID))
		{
			uiSound=SoundGetIndexByID(uiSoundID);
			if(uiSound!=NO_SAMPLE)
			{
				SoundStopIndex(uiSound);
				return(TRUE);
			}
		}
	}

	return(FALSE);
}

//*******************************************************************************
// SoundSetMemoryLimit
//
//		Specifies how much memory the sound system is allowed to dynamically
// allocate. Once this limit is reached, the cache code will start dropping the
// least-used samples. You should always set the limit higher by a good margin
// than your actual memory requirements, to give the cache some elbow room.
//
//	Returns:	TRUE if the limit was set, or FALSE if the memory already used is
//						greater than the limit requested.
//
//*******************************************************************************
BOOLEAN SoundSetMemoryLimit(UINT32 uiLimit)
{
	if(guiSoundMemoryLimit < guiSoundMemoryUsed)
		return(FALSE);

	guiSoundMemoryLimit=uiLimit;
	return(TRUE);
}

//*******************************************************************************
// SoundGetSystemInfo
//
//		Returns information about the capabilities of the hardware. Currently does
//	nothing.
//
//	Returns:	FALSE, always
//
//*******************************************************************************
BOOLEAN SoundGetSystemInfo(void)
{
	return(FALSE);
}

//*****************************************************************************************
// SoundSetDefaultVolume
//
// Sets the volume to use when a default is not chosen.
//
// Returns BOOLEAN			-
//
// UINT32 uiVolume			-
//
// Created:	3/28/00 Derek Beland
//*****************************************************************************************
void SoundSetDefaultVolume(UINT32 uiVolume)
{
	guiSoundDefaultVolume=__min(uiVolume, MAX_VOLUME);
}

//*****************************************************************************************
// SoundGetDefaultVolume
//
//
//
// Returns UINT32			 -
//
// UINT32 uiVolume			-
//
// Created:	3/28/00 Derek Beland
//*****************************************************************************************
UINT32 SoundGetDefaultVolume(void)
{
	return(guiSoundDefaultVolume);
}

//*******************************************************************************
// SoundStopAll
//
//		Stops all currently playing sounds.
//
//	Returns:	TRUE, always
//
//*******************************************************************************
BOOLEAN SoundStopAll(void)
{
UINT32 uiCount;

	SoundLog("	Stopping all sounds");

	if(fSoundSystemInit)
	{
		for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
				SoundStopIndex(uiCount);
	}

	return(TRUE);
}


//*******************************************************************************
// SoundSetVolume
//
//		Sets the volume on a currently playing sound.
//
//	Returns:	TRUE if the volume was actually set on the sample, FALSE if the
//						sample had already expired or couldn't be found
//
//*******************************************************************************
BOOLEAN SoundSetVolume(UINT32 uiSoundID, UINT32 uiVolume)
{
UINT32 uiSound, uiVolCap;

	if(fSoundSystemInit)
	{
		uiVolCap=__min(uiVolume, MAX_VOLUME);

		if((uiSound=SoundGetIndexByID(uiSoundID))!=NO_SAMPLE)
		{
			pSoundList[uiSound].uiFadeVolume = uiVolume;
			return(SoundSetVolumeIndex(uiSound, uiVolume));
		}
	}

	return(FALSE);
}


//*****************************************************************************************
// SoundSetVolumeIndex
//
// Sounds the volume on a sound channel.
//
// Returns BOOLEAN			- TRUE if the volume was set
//
// UINT32 uiChannel			- Sound channel
// UINT32 uiVolume			- New volume 0-127
//
// Created:	3/17/00 Derek Beland
//*****************************************************************************************
BOOLEAN SoundSetVolumeIndex(UINT32 uiChannel, UINT32 uiVolume)
{
UINT32 uiVolCap;

	if(fSoundSystemInit)
	{
		uiVolCap=__min(uiVolume, MAX_VOLUME);

		if( pSoundList[uiChannel].hStream!=NULL )
		{
			SDL_SetAudioStreamGain(pSoundList[uiChannel].hStream, (float)uiVolCap / 127.0f);
			pSoundList[uiChannel].uiFMODChannel = uiVolCap;
		}

		return(TRUE);
	}

	return(FALSE);
}

//*******************************************************************************
// SoundSetPan
//
//		Sets the pan on a currently playing sound.
//
//	Returns:	TRUE if the pan was actually set on the sample, FALSE if the
//						sample had already expired or couldn't be found
//
//*******************************************************************************
BOOLEAN SoundSetPan(UINT32 uiSoundID, UINT32 uiPan)
{
UINT32 uiSound, uiPanCap;

	if(fSoundSystemInit)
	{
		uiPanCap=__min(uiPan, 255);
		(void)uiPanCap;

		if((uiSound=SoundGetIndexByID(uiSoundID))!=NO_SAMPLE)
		{
			// SDL3 audio: no direct pan API, skip (streams play centered)
			return(TRUE);
		}
	}

	return(FALSE);
}


//*******************************************************************************
// SoundGetVolume
//
//		Returns the current volume setting of a sound that is playing. If the sound
//	has expired, or could not be found, SOUND_ERROR is returned.
//
//*******************************************************************************
UINT32 SoundGetVolume(UINT32 uiSoundID)
{
UINT32 uiSound;

	if(fSoundSystemInit)
	{
		if((uiSound=SoundGetIndexByID(uiSoundID))!=NO_SAMPLE)
			return(SoundGetVolumeIndex(uiSound));
	}

	return(SOUND_ERROR);
}


//*****************************************************************************************
// SoundGetVolumeIndex
//
// Returns the current volume of a sound channel.
//
// Returns UINT32			 - Volume 0-127
//
// UINT32 uiChannel			- Channel
//
// Created:	3/17/00 Derek Beland
//*****************************************************************************************
UINT32 SoundGetVolumeIndex(UINT32 uiChannel)
{
	if(fSoundSystemInit)
	{
		if( pSoundList[uiChannel].hStream!=NULL )
			return(pSoundList[uiChannel].uiFMODChannel); // cached volume 0-127
	}

	return(SOUND_ERROR);
}

//*******************************************************************************
// SoundServiceRandom
//
//		This function should be polled by the application if random samples are
//	used. The time marks on each are checked and if it is time to spawn a new
//	instance of the sound, the number already in existance are checked, and if
//	there is room, a new one is made and the count updated.
//		If random samples are not being used, there is no purpose in polling this
//	function.
//
//	Returns:	TRUE if a new random sound was created, FALSE if nothing was done.
//
//*******************************************************************************
BOOLEAN SoundServiceRandom(void)
{
UINT32 uiCount;
BOOLEAN fRandomSoundWasCreated=FALSE;

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
	{
		if(!(pSampleList[uiCount].uiFlags&SAMPLE_RANDOM_MANUAL) && SoundRandomShouldPlay(uiCount))
			fRandomSoundWasCreated |= SoundStartRandom(uiCount);
	}

	return(fRandomSoundWasCreated);
}

//*******************************************************************************
// SoundRandomShouldPlay
//
//	Determines whether a random sound is ready for playing or not.
//
//	Returns:	TRUE if a the sample should be played.
//
//*******************************************************************************
BOOLEAN SoundRandomShouldPlay(UINT32 uiSample)
{
	if(pSampleList[uiSample].uiFlags&SAMPLE_RANDOM)
		if(pSampleList[uiSample].uiTimeNext <= GetTickCount())
			if(pSampleList[uiSample].uiInstances < pSampleList[uiSample].uiMaxInstances)
			{
				return(TRUE);
			}

	return(FALSE);
}

//*******************************************************************************
// SoundStartRandom
//
//	Starts an instance of a random sample.
//
//	Returns:	TRUE if a new random sound was created, FALSE if nothing was done.
//
//*******************************************************************************
UINT32 SoundStartRandom(UINT32 uiSample)
{
UINT32 uiChannel, uiSoundID;
SOUNDPARMS spParms;

	if((uiChannel=SoundGetFreeChannel())!=SOUND_ERROR)
	{
		memset(&spParms, 0xff, sizeof(SOUNDPARMS));
		spParms.EOSCallback = NULL;
		spParms.pCallbackData = NULL;

		spParms.uiVolume=pSampleList[uiSample].uiVolMin+Random(pSampleList[uiSample].uiVolMax-pSampleList[uiSample].uiVolMin);
		spParms.uiPan=pSampleList[uiSample].uiPanMin+Random(pSampleList[uiSample].uiPanMax-pSampleList[uiSample].uiPanMin);
		spParms.uiLoop=1;
		spParms.uiPriority=pSampleList[uiSample].uiPriority;

		if((uiSoundID=SoundStartSample(uiSample, uiChannel, &spParms))!=SOUND_ERROR)
		{
			pSampleList[uiSample].uiTimeNext=GetTickCount()+pSampleList[uiSample].uiTimeMin+Random(pSampleList[uiSample].uiTimeMax-pSampleList[uiSample].uiTimeMin);
			pSampleList[uiSample].uiInstances++;
			//SoundLog((CHAR8 *)String("	SoundPlayRandom():	Sample #%d = '%s'", uiSample, pFilename ) );
			return(TRUE);
		}
		else
			SoundLog((CHAR8 *)String("	ERROR in SoundStartRandom(): Sample #%d start error - %s", uiSample, FMOD_ErrorString(FSOUND_GetError())));
	}
	else
		SoundLog("	ERROR in SoundStartRandom(): Failed to get free channel");
	return(FALSE);
}

//*******************************************************************************
// SoundStopAllRandom
//
//		This function should be polled by the application if random samples are
//	used. The time marks on each are checked and if it is time to spawn a new
//	instance of the sound, the number already in existance are checked, and if
//	there is room, a new one is made and the count updated.
//		If random samples are not being used, there is no purpose in polling this
//	function.
//
//	Returns:	TRUE if a new random sound was created, FALSE if nothing was done.
//
//*******************************************************************************
BOOLEAN SoundStopAllRandom(void)
{
UINT32 uiChannel, uiSample;

	// Stop all currently playing random sounds
	for(uiChannel=0; uiChannel < SOUND_MAX_CHANNELS; uiChannel++)
	{
		if( pSoundList[uiChannel].hStream!=NULL )
		{
			uiSample=pSoundList[uiChannel].uiSample;

			// if this was a random sample, decrease the iteration count
			if (uiSample != -1 && (pSampleList[uiSample].uiFlags & SAMPLE_RANDOM))
			{
				SoundStopIndex(uiChannel);
			}
		}
	}

	// Unlock all random sounds so they can be dumped from the cache, and
	// take the random flag off so they won't be serviced/played
	for(uiSample=0; uiSample < SOUND_MAX_CACHED; uiSample++)
	{
		if(pSampleList[uiSample].uiFlags & SAMPLE_RANDOM)
			pSampleList[uiSample].uiFlags &= (~(SAMPLE_RANDOM | SAMPLE_LOCKED));
	}

	return(TRUE);
}

//*******************************************************************************
// SoundServiceStreams
//
//		Can be polled in tight loops where sound buffers might starve due to heavy
//	hardware use, etc. Streams DO NOT normally need to be serviced manually, but
//	in some cases (heavy file loading) it might be desirable.
//
//		If you are using the end of sample callbacks, you must call this function
//	periodically to check the sample's status.
//
//	Returns:	TRUE always.
//
//*******************************************************************************
BOOLEAN SoundServiceStreams(void)
{
UINT32 uiCount;

	if(fSoundSystemInit)
	{
		for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
		{
			// Original (1.13, MSS): this block was gated on "the channel owns any
			// sound handle" - hMSS || hMSSStream || hM3D. The SDL3 port added an
			// extra "&& uiSample == -1", which inverted the intent: a channel only
			// got serviced when it had NO active sample. Playing channels were
			// therefore never serviced at all - volume fades never ran and finished
			// streams were never reaped, so the 128 channels leaked until exhausted.
			if( pSoundList[uiCount].hStream != NULL )
			{
				SoundPumpStream(uiCount);

				// If a sound has a handle, but isn't playing, stop it and free up the handle
				// (Only for non-looping sounds - looping sounds re-use their buffer or stream continuously)
				if(!pSoundList[uiCount].fLooping && !SoundIsPlaying(pSoundList[uiCount].uiSoundID))
				{
					SoundStopIndex(uiCount);
				}
				else
				{ // Check the volume fades on currently playing sounds
					UINT32 uiVolume = SoundGetVolumeIndex(uiCount);
					UINT32 uiTime = GetTickCount();

					if((uiVolume != pSoundList[uiCount].uiFadeVolume) && (uiTime >= (pSoundList[uiCount].uiFadeTime + pSoundList[uiCount].uiFadeRate)) )
					{
						if(uiVolume < pSoundList[uiCount].uiFadeVolume)
							SoundSetVolumeIndex(uiCount, ++uiVolume);
						else if(uiVolume > pSoundList[uiCount].uiFadeVolume)
						{
							uiVolume--;
							if(!uiVolume && pSoundList[uiCount].fStopAtZero)
							{
								SoundStopIndex(uiCount);
								SoundLog((CHAR8 *)String("	SoundServiceStreams(): Stop at zero volume on channel %d", uiCount));
							}
							else
								SoundSetVolumeIndex(uiCount, uiVolume);
						}

						pSoundList[uiCount].uiFadeTime = uiTime;
					}
				}
			}
		}
	}

	return(TRUE);
}


//*******************************************************************************
// SoundGetPosition
//
//	Reports the current time position of the sample.
//
//	Note: You should be checking SoundIsPlaying very carefully while
//	calling this function.
//
//	Returns:	The current time of the sample in milliseconds.
//
//*******************************************************************************
UINT32 SoundGetPosition(UINT32 uiSoundID)
{
UINT32 uiSound, uiTime, uiPosition;

	if(fSoundSystemInit)
	{
		if((uiSound=SoundGetIndexByID(uiSoundID))!=NO_SAMPLE)
		{
			uiTime=GetTickCount();
			// check for rollover
			if(uiTime < pSoundList[uiSound].uiTimeStamp)
				uiPosition=(0-pSoundList[uiSound].uiTimeStamp)+uiTime;
			else
				uiPosition=(uiTime-pSoundList[uiSound].uiTimeStamp);

			return(uiPosition);
		}
	}
	return(0);
}


//*******************************************************************************
// Cacheing Subsystem
//*******************************************************************************

//*******************************************************************************
// SoundInitCache
//
//		Zeros out the structures of the sample list.
//
//*******************************************************************************
BOOLEAN SoundInitCache(void)
{
	UINT32 uiCount;

	SoundLog("Init cache...");
	SoundLog((CHAR8 *)String("	Using %d cache slots", SOUND_MAX_CACHED));

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
	{
		memset(&pSampleList[uiCount], 0, sizeof(SAMPLETAG));
	}

	return(TRUE);
}

//*******************************************************************************
// SoundShutdownCache
//
//		Empties out the cache.
//
//	Returns: TRUE, always
//
//*******************************************************************************
BOOLEAN SoundShutdownCache(void)
{
	SoundEmptyCache();
	SoundLog("Cache shutdown");
	return(TRUE);
}

//*******************************************************************************
// SoundSetCacheThreshold
//
//		Sets the sound size above which samples will be played double-buffered,
// below which they will be loaded into the cache.
//
//	Returns: TRUE, always
//
//*******************************************************************************
BOOLEAN SoundSetCacheThreshhold(UINT32 uiThreshold)
{
	if(uiThreshold==0)
		guiSoundCacheThreshold=SOUND_DEFAULT_THRESH;
	else
		guiSoundCacheThreshold=uiThreshold;

	return(TRUE);
}

//*******************************************************************************
// SoundEmptyCache
//
//		Frees up all samples in the cache.
//
//	Returns: TRUE, always
//
//*******************************************************************************
BOOLEAN SoundEmptyCache(void)
{
UINT32 uiCount;

	SoundLog("Cleaning cache");
	SoundStopAll();

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
		SoundFreeSampleIndex(uiCount);

	return(TRUE);
}


//*******************************************************************************
// SoundLoadSample
//
//		Loads a sample into cache.
//
//	Returns: Sample index, if OK. NO_SAMPLE - if error.
//
//*******************************************************************************
UINT32 SoundLoadSample(STR pFilename)
{
UINT32 uiSample=NO_SAMPLE;

	if((uiSample=SoundGetCached(pFilename))!=NO_SAMPLE)
		return(uiSample);

	return(SoundLoadDisk(pFilename));
}

//*******************************************************************************
// SoundLockSample
//
//		Locks a sample into cache memory, so the cacheing system won't release it
//	when it needs room.
//
//	Returns: The sample index if successful, NO_SAMPLE if the file wasn't found
//						in the cache.
//
//*******************************************************************************
UINT32 SoundLockSample(STR pFilename)
{
UINT32 uiSample;

	if((uiSample=SoundGetCached(pFilename))!=NO_SAMPLE)
	{
		pSampleList[uiSample].uiFlags|=SAMPLE_LOCKED;
		return(uiSample);
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundUnlockSample
//
//		Removes the lock on a sample so the cache is free to dump it when necessary.
//
//	Returns: The sample index if successful, NO_SAMPLE if the file wasn't found
//						in the cache.
//
//*******************************************************************************
UINT32 SoundUnlockSample(STR pFilename)
{
UINT32 uiSample;

	if((uiSample=SoundGetCached(pFilename))!=NO_SAMPLE)
	{
		pSampleList[uiSample].uiFlags&=(~SAMPLE_LOCKED);
		return(uiSample);
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundFreeSample
//
//		Releases the resources associated with a sample from the cache.
//
//	Returns: The sample index if successful, NO_SAMPLE if the file wasn't found
//						in the cache.
//
//*******************************************************************************
UINT32 SoundFreeSample(STR pFilename)
{
UINT32 uiSample;

	if((uiSample=SoundGetCached(pFilename))!=NO_SAMPLE)
	{
		if(!SoundSampleIsPlaying(uiSample))
		{
			SoundFreeSampleIndex(uiSample);
			return(uiSample);
		}
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundGetCached
//
//		Tries to locate a sound by looking at what is currently loaded in the
//	cache.
//
//	Returns: The sample index if successful, NO_SAMPLE if the file wasn't found
//						in the cache.
//
//*******************************************************************************
UINT32 SoundGetCached(STR pFilename)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
	{
		if(_stricmp(pSampleList[uiCount].pName, pFilename)==0)
			return(uiCount);
	}

	return(NO_SAMPLE);
}

// Ogg Vorbis decoder (public domain, ext/stb). 1.13 ships many weapon and
// speech samples as .ogg, while SDL_LoadWAV_IO understands only RIFF/WAVE,
// so those samples used to fail with "Could not find RIFF or WAVE identifiers".
extern "C" int stb_vorbis_decode_memory(const unsigned char* mem, int len, int* channels, int* sample_rate, short** output);
extern "C" short* Ja2Mp3DecodeMemory(const void* pMem, unsigned int uiSize, int* piChannels, int* piRate, unsigned int* puiFrames);

static void SoundPutU16(UINT8* p, UINT16 v)
{
	p[0] = (UINT8)(v & 0xFF);
	p[1] = (UINT8)((v >> 8) & 0xFF);
}

static void SoundPutU32(UINT8* p, UINT32 v)
{
	p[0] = (UINT8)(v & 0xFF);
	p[1] = (UINT8)((v >> 8) & 0xFF);
	p[2] = (UINT8)((v >> 16) & 0xFF);
	p[3] = (UINT8)((v >> 24) & 0xFF);
}

// Wraps interleaved PCM16 data into a self-contained RIFF/WAVE image allocated
// from the SGP heap (the sample cache owns and frees it via MemFree).
static UINT8* SoundBuildWavFromPcm(const short* pPcm, UINT32 uiFrames, int iChannels, int iRate, UINT32* puiWavSize)
{
	if (puiWavSize != NULL) *puiWavSize = 0;
	if (pPcm == NULL || uiFrames == 0 || iChannels <= 0 || iChannels > 2 || iRate <= 0) return NULL;

	const UINT32 uiDataSize = uiFrames * (UINT32)iChannels * sizeof(short);
	const UINT32 uiTotalSize = 44 + uiDataSize;
	UINT8* pWav = (UINT8*)MemAlloc(uiTotalSize);
	if (pWav == NULL) return NULL;

	memcpy(pWav, "RIFF", 4);
	SoundPutU32(pWav + 4, 36 + uiDataSize);
	memcpy(pWav + 8, "WAVEfmt ", 8);
	SoundPutU32(pWav + 16, 16);
	SoundPutU16(pWav + 20, 1); // PCM
	SoundPutU16(pWav + 22, (UINT16)iChannels);
	SoundPutU32(pWav + 24, (UINT32)iRate);
	SoundPutU32(pWav + 28, (UINT32)iRate * (UINT32)iChannels * 2);
	SoundPutU16(pWav + 32, (UINT16)(iChannels * 2));
	SoundPutU16(pWav + 34, 16);
	memcpy(pWav + 36, "data", 4);
	SoundPutU32(pWav + 40, uiDataSize);
	memcpy(pWav + 44, pPcm, uiDataSize);

	if (puiWavSize != NULL) *puiWavSize = uiTotalSize;
	return pWav;
}

// Decodes an Ogg Vorbis buffer into a self-contained PCM16 WAV image.
// Returns NULL when the buffer is not Ogg or cannot be decoded.
static UINT8* SoundDecodeOggToWav(const void* pData, UINT32 uiSize, UINT32* puiWavSize)
{
	if (puiWavSize != NULL) *puiWavSize = 0;
	if (pData == NULL || uiSize < 4 || memcmp(pData, "OggS", 4) != 0) return NULL;

	int iChannels = 0, iRate = 0;
	short* pPcm = NULL;
	const int iFrames = stb_vorbis_decode_memory((const unsigned char*)pData, (int)uiSize, &iChannels, &iRate, &pPcm);
	if (iFrames <= 0 || pPcm == NULL || iChannels <= 0 || iChannels > 2 || iRate <= 0)
	{
		if (pPcm != NULL) free(pPcm);
		return NULL;
	}

	UINT8* pWav = SoundBuildWavFromPcm(pPcm, (UINT32)iFrames, iChannels, iRate, puiWavSize);
	free(pPcm);
	return pWav;
}

// Decodes an MP3 buffer into a self-contained PCM16 WAV image.
static UINT8* SoundDecodeMp3ToWav(const void* pData, UINT32 uiSize, UINT32* puiWavSize)
{
	if (puiWavSize != NULL) *puiWavSize = 0;
	if (pData == NULL || uiSize < 4) return NULL;

	int iChannels = 0, iRate = 0;
	unsigned int uiFrames = 0;
	short* pPcm = Ja2Mp3DecodeMemory(pData, uiSize, &iChannels, &iRate, &uiFrames);
	if (pPcm == NULL || uiFrames == 0)
		return NULL;

	UINT8* pWav = SoundBuildWavFromPcm(pPcm, (UINT32)uiFrames, iChannels, iRate, puiWavSize);
	free(pPcm);
	return pWav;
}

// Converts any compressed sample the engine may encounter into a PCM16 WAV
// image. Returns NULL for plain WAV (nothing to convert) or undecodable data.
static UINT8* SoundDecodeCompressedToWav(const void* pData, UINT32 uiSize, UINT32* puiWavSize)
{
	if (puiWavSize != NULL) *puiWavSize = 0;
	if (pData == NULL || uiSize < 4) return NULL;

	if (memcmp(pData, "OggS", 4) == 0)
		return SoundDecodeOggToWav(pData, uiSize, puiWavSize);

	const UINT8* pBytes = (const UINT8*)pData;
	const bool fMp3 = (pBytes[0] == 'I' && pBytes[1] == 'D' && pBytes[2] == '3') ||
	                  (pBytes[0] == 0xFF && (pBytes[1] & 0xE0) == 0xE0);
	if (fMp3)
		return SoundDecodeMp3ToWav(pData, uiSize, puiWavSize);

	return NULL;
}

// True when the buffer starts with a compressed container the engine cannot
// hand to SDL_LoadWAV_IO directly (Ogg Vorbis or MPEG audio).
static BOOLEAN SoundIsCompressedBuffer(const void* pData, UINT32 uiSize)
{
	if (pData == NULL || uiSize < 4) return FALSE;
	if (memcmp(pData, "OggS", 4) == 0) return TRUE;

	const UINT8* pBytes = (const UINT8*)pData;
	return (pBytes[0] == 'I' && pBytes[1] == 'D' && pBytes[2] == '3') ||
	       (pBytes[0] == 0xFF && (pBytes[1] & 0xE0) == 0xE0);
}

//*******************************************************************************
// SoundLoadDisk
//
//		Loads a sound file from disk into the cache, allocating memory and a slot
//	for storage.
//
//
//	Returns: The sample index if successful, NO_SAMPLE if the file wasn't found
//						in the cache.
//
//*******************************************************************************
UINT32 SoundLoadDisk(STR pFilename)
{
HWFILE	hFile;
UINT32	uiSize, uiSample;
BOOLEAN fRemoved;

	if((hFile=FileOpen(pFilename, FILE_ACCESS_READ, FALSE))!=0)
	{
		uiSize=FileGetSize(hFile);
		if(uiSize == 0)
		{
			return NO_SAMPLE;
		}

		// if insufficient memory, start unloading old samples until either
		// there's nothing left to unload, or we fit
		fRemoved=TRUE;
		while(((uiSize + guiSoundMemoryUsed) > guiSoundMemoryLimit) && (fRemoved))
			fRemoved=SoundCleanCache();

		// if we still don't fit
		if((uiSize + guiSoundMemoryUsed) > guiSoundMemoryLimit)
		{
			SoundLog((CHAR8 *)String("	ERROR in SoundLoadDisk():	trying to play '%s', not enough memory", pFilename ) );
			FileClose(hFile);
			return(NO_SAMPLE);
		}

		// if all the sample slots are full, unloading one
		if((uiSample=SoundGetEmptySample())==NO_SAMPLE)
		{
			SoundCleanCache();
			uiSample=SoundGetEmptySample();
		}

		// if we still don't have a sample slot
		if(uiSample==NO_SAMPLE)
		{
			SoundLog((CHAR8 *)String("	ERROR in SoundLoadDisk(): Trying to play '%s', cache slots are full", pFilename ) );
			FileClose(hFile);
			return(NO_SAMPLE);
		}

		memset(&pSampleList[uiSample], 0, sizeof(SAMPLETAG));

		if((pSampleList[uiSample].pData=MemAlloc(uiSize))==NULL)
		{
			SoundLog((CHAR8 *)String("	ERROR in SoundLoadDisk(): Trying to play '%s', memory allocation failed", pFilename ) );
			FileClose(hFile);
			return(NO_SAMPLE);
		}

		guiSoundMemoryUsed+=uiSize;

		FileRead(hFile, pSampleList[uiSample].pData, uiSize, NULL);
		FileClose(hFile);

		// JA2 1.13 ships weapon/speech samples as Ogg Vorbis, some music as MP3.
		// Expand them to a PCM WAV image in memory so SDL_LoadWAV_IO can play them.
		if(SoundIsCompressedBuffer(pSampleList[uiSample].pData, uiSize))
		{
			UINT32 uiWavSize = 0;
			UINT8* pWav = SoundDecodeCompressedToWav(pSampleList[uiSample].pData, uiSize, &uiWavSize);
			if(pWav == NULL)
			{
				SoundLog((CHAR8 *)String("	ERROR in SoundLoadDisk(): failed to decode compressed audio '%s'", pFilename));
				MemFree(pSampleList[uiSample].pData);
				guiSoundMemoryUsed -= uiSize;
				memset(&pSampleList[uiSample], 0, sizeof(SAMPLETAG));
				return(NO_SAMPLE);
			}
			MemFree(pSampleList[uiSample].pData);
			guiSoundMemoryUsed -= uiSize;
			pSampleList[uiSample].pData = pWav;
			guiSoundMemoryUsed += uiWavSize;
			uiSize = uiWavSize;

			// decoded PCM is much larger than the Ogg source; make room if needed
			while((guiSoundMemoryUsed > guiSoundMemoryLimit) && SoundCleanCache())
				;
		}

		strcpy(pSampleList[uiSample].pName, pFilename);
		_strupr(pSampleList[uiSample].pName);
		pSampleList[uiSample].uiSize=uiSize;
		pSampleList[uiSample].uiFlags|=SAMPLE_ALLOCATED;
		return(uiSample);
	}

	else
	{
		SoundLog((CHAR8 *)String("	ERROR in SoundLoadDisk(): Failed to open '%s'", pFilename));
	}
	return(NO_SAMPLE);
}


//*******************************************************************************
// SoundCleanCache
//
//		Removes the least-used sound from the cache to make room.
//
//	Returns:	TRUE if a sample was freed, FALSE if none
//
//*******************************************************************************
BOOLEAN SoundCleanCache(void)
{
UINT32 uiCount, uiLowestHits=NO_SAMPLE, uiLowestHitsCount=0;

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
	{
		if((pSampleList[uiCount].uiFlags&SAMPLE_ALLOCATED) &&
			!(pSampleList[uiCount].uiFlags&SAMPLE_LOCKED))
		{
			if((uiLowestHits==NO_SAMPLE) || (uiLowestHitsCount < pSampleList[uiCount].uiCacheHits))
			{
				if(!SoundSampleIsPlaying(uiCount))
				{
					uiLowestHits=uiCount;
					uiLowestHitsCount=pSampleList[uiCount].uiCacheHits;
				}
			}
		}
	}

	if(uiLowestHits!=NO_SAMPLE)
	{
		SoundFreeSampleIndex(uiLowestHits);
		return(TRUE);
	}

	return(FALSE);
}

//*******************************************************************************
// Low Level Interface (Local use only)
//*******************************************************************************

//*******************************************************************************
// SoundSampleIsPlaying
//
//		Returns TRUE/FALSE that a sample is currently in use for playing a sound.
//
//*******************************************************************************
BOOLEAN SoundSampleIsPlaying(UINT32 uiSample)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
	{
		if(pSoundList[uiCount].uiSample==uiSample)
			return(TRUE);
	}

	return(FALSE);
}

//*******************************************************************************
// SoundGetEmptySample
//
//		Returns the slot number of an available sample index.
//
//	Returns:	A free sample index, or NO_SAMPLE if none are left.
//
//*******************************************************************************
UINT32 SoundGetEmptySample(void)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CACHED; uiCount++)
	{
		if(!(pSampleList[uiCount].uiFlags&SAMPLE_ALLOCATED))
			return(uiCount);
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundFreeSampleIndex
//
//		Frees up a sample referred to by it's index slot number.
//
//	Returns:	Slot number if something was free, NO_SAMPLE otherwise.
//
//*******************************************************************************
UINT32 SoundFreeSampleIndex(UINT32 uiSample)
{
	if(pSampleList[uiSample].uiFlags&SAMPLE_ALLOCATED)
	{
		if(pSampleList[uiSample].pData!=NULL)
		{
			guiSoundMemoryUsed-=pSampleList[uiSample].uiSize;
			MemFree(pSampleList[uiSample].pData);
		}

		memset(&pSampleList[uiSample], 0, sizeof(SAMPLETAG));
		return(uiSample);
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundGetIndexByID
//
//		Searches out a sound instance referred to by it's ID number.
//
//	Returns:	If the instance was found, the slot number. NO_SAMPLE otherwise.
//
//*******************************************************************************
UINT32 SoundGetIndexByID(UINT32 uiSoundID)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
	{
		if(pSoundList[uiCount].uiSoundID==uiSoundID)
			return(uiCount);
	}

	return(NO_SAMPLE);
}

//*******************************************************************************
// SoundInitHardware
//
//		Initializes the sound hardware through the SDL3 audio device, letting it pick the
//	best available output format and mixing rate.
//
//	Returns:	TRUE if the hardware was initialized, FALSE otherwise.
//
//*******************************************************************************
BOOLEAN SoundInitHardware(void)
{
	SoundLog("Init SDL3 audio...");

	// Open default playback device (SDL3 will pick the best format automatically)
	g_SDL3AudioDevice = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL);
	if (g_SDL3AudioDevice == 0)
	{
		DBGC(0, "[SND] ERROR: SDL_OpenAudioDevice failed: %s", SDL_GetError());
		SoundLog((CHAR8*)String("\tSDL3 audio open failed: %s", SDL_GetError()));
		return FALSE;
	}

	// Driver is ready
	hSoundDriver = TRUE;
	fDirectSound = FALSE;

	SDL_AudioSpec spec;
	int sampleFrames = 0;
	if (SDL_GetAudioDeviceFormat(g_SDL3AudioDevice, &spec, &sampleFrames))
	{
		DBGC(0, "[SND] SDL3 audio device opened (id=%u): %dHz %dch format=0x%x buffer=%d frames",
			(unsigned)g_SDL3AudioDevice, spec.freq, spec.channels, (unsigned)spec.format, sampleFrames);
	}
	else
	{
		DBGC(0, "[SND] SDL3 audio device opened (id=%u)", (unsigned)g_SDL3AudioDevice);
	}
	SoundLog((CHAR8*)String("\tSDL3 audio device opened (id=%u)", (unsigned)g_SDL3AudioDevice));
	return TRUE;
}

//*******************************************************************************
// SoundShutdownHardware
//
//		Shuts down the system hardware.
//
//	Returns:	TRUE always.
//
//*******************************************************************************
BOOLEAN SoundShutdownHardware(void)
{
	if (g_SDL3AudioDevice != 0)
	{
		SDL_CloseAudioDevice(g_SDL3AudioDevice);
		g_SDL3AudioDevice = 0;
	}
	SoundLog("\tSDL3 audio closed");
	return TRUE;
}

//*******************************************************************************
// SoundGetFreeChannel
//
//		Finds an unused sound channel in the channel list.
//
//	Returns:	Index of a sound channel if one was found, SOUND_ERROR if not.
//
//*******************************************************************************
UINT32 SoundGetFreeChannel(void)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
	{
		if(!SoundIsPlaying(pSoundList[uiCount].uiSoundID))
		{
			SoundStopIndex(uiCount);
		}

		if( pSoundList[uiCount].hStream==NULL )
			return(uiCount);
	}

	return(SOUND_ERROR);
}

//*******************************************************************************
// SoundStartSample
//
//		Starts up a sample on the specified channel. Override parameters are passed
//	in through the structure pointer pParms. Any entry with a value of 0xffffffff
//	will be filled in by the system.
//
//	Returns:	Unique sound ID if successful, SOUND_ERROR if not.
//
//*******************************************************************************
UINT32 SoundStartSample(UINT32 uiSample, UINT32 uiChannel, SOUNDPARMS *pParms)
{
	UINT32 uiSoundID;

	if (!fSoundSystemInit || g_SDL3AudioDevice == 0)
		return(SOUND_ERROR);

	if (pSoundList[uiChannel].hStream != NULL)
	{
		SDL_DestroyAudioStream(pSoundList[uiChannel].hStream);
		pSoundList[uiChannel].hStream = NULL;
	}

	SDL_AudioSpec wavSpec;
	Uint8 *wavBuf = NULL;
	Uint32 wavLen = 0;
	SDL_IOStream *io = SDL_IOFromConstMem(pSampleList[uiSample].pData, (size_t)pSampleList[uiSample].uiSize);
	if (!SDL_LoadWAV_IO(io, true, &wavSpec, &wavBuf, &wavLen))
	{
		SoundLog((CHAR8 *)String(" ERROR in SoundStartSample(): SDL_LoadWAV_IO failed: %s", SDL_GetError()));
		return(SOUND_ERROR);
	}

	pSoundList[uiChannel].hStream = SDL_CreateAudioStream(&wavSpec, NULL);
	if (pSoundList[uiChannel].hStream == NULL)
	{
		SDL_free(wavBuf);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartSample(): SDL_CreateAudioStream failed: %s", SDL_GetError()));
		return(SOUND_ERROR);
	}

	if (!SDL_BindAudioStream(g_SDL3AudioDevice, pSoundList[uiChannel].hStream))
	{
		SDL_DestroyAudioStream(pSoundList[uiChannel].hStream);
		pSoundList[uiChannel].hStream = NULL;
		SDL_free(wavBuf);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartSample(): SDL_BindAudioStream failed: %s", SDL_GetError()));
		return(SOUND_ERROR);
	}

	// Loop handling
	int loops = 1;
	if ((pParms != NULL) && (pParms->uiLoop != SOUND_PARMS_DEFAULT))
	{
		if (pParms->uiLoop == 0)
		{
			pSampleList[uiSample].uiFlags |= SAMPLE_LOCKED;
			pSoundList[uiChannel].fLooping = TRUE;
			loops = 16; // pre-queue for ambient loops
		}
		else
		{
			loops = (int)pParms->uiLoop;
		}
	}

	for (int i = 0; i < loops; ++i)
	{
		SDL_PutAudioStreamData(pSoundList[uiChannel].hStream, wavBuf, (int)wavLen);
	}
	SDL_free(wavBuf);

	// Volume
	UINT32 uiVol = guiSoundDefaultVolume;
	if ((pParms != NULL) && (pParms->uiVolume != SOUND_PARMS_DEFAULT))
		uiVol = __min(pParms->uiVolume, MAX_VOLUME);

	SDL_SetAudioStreamGain(pSoundList[uiChannel].hStream, (float)uiVol / 127.0f);
	pSoundList[uiChannel].uiFMODChannel = uiVol;

	// Priority
	if ((pParms != NULL) && (pParms->uiPriority != SOUND_PARMS_DEFAULT))
		pSoundList[uiChannel].uiPriority = pParms->uiPriority;
	else
		pSoundList[uiChannel].uiPriority = PRIORITY_MAX;

	// Callback at end of playback
	if ((pParms != NULL) &&
	    (pParms->EOSCallback != NULL) &&
	    ((uintptr_t)pParms->EOSCallback != (uintptr_t)SOUND_PARMS_DEFAULT) &&
	    ((uintptr_t)pParms->EOSCallback != (uintptr_t)-1))
	{
		pSoundList[uiChannel].EOSCallback = pParms->EOSCallback;
		pSoundList[uiChannel].pCallbackData = pParms->pCallbackData;
	}
	else
	{
		pSoundList[uiChannel].EOSCallback = NULL;
		pSoundList[uiChannel].pCallbackData = NULL;
	}

	// Other stuff...
	uiSoundID = SoundGetUniqueID();
	pSoundList[uiChannel].uiSoundID = uiSoundID;
	pSoundList[uiChannel].uiSample = uiSample;
	pSoundList[uiChannel].uiTimeStamp = GetTickCount();
	pSoundList[uiChannel].uiFadeVolume = uiVol;

	pSampleList[uiSample].uiCacheHits++;

	return(uiSoundID);
}

//*******************************************************************************
// SoundStartStream
//
//		Starts up a stream on the specified channel. Override parameters are passed
//	in through the structure pointer pParms. Any entry with a value of 0xffffffff
//	will be filled in by the system.
//
//	Returns:	Unique sound ID if successful, SOUND_ERROR if not.
//
//*******************************************************************************
UINT32 SoundStartStream(STR pFilename, UINT32 uiChannel, SOUNDPARMS *pParms)
{
	if (!fSoundSystemInit || g_SDL3AudioDevice == 0)
	{
		DBGC(0, "[SND] SoundStartStream: init check failed (init=%d, dev=%u)", (int)fSoundSystemInit, (unsigned)g_SDL3AudioDevice);
		return(SOUND_ERROR);
	}

	CHAR8 zFoundFilename[512];
	STR pActualFilename = pFilename;
	if (SoundFileExists(pFilename, zFoundFilename))
	{
		pActualFilename = zFoundFilename;
	}

	DBGC(0, "[SND] SoundStartStream: loading '%s' (orig '%s')", pActualFilename, pFilename);

	HWFILE hFile = FileOpen(pActualFilename, FILE_ACCESS_READ, FALSE);
	if (!hFile)
	{
		DBGC(0, "[SND] SoundStartStream: FileOpen failed ('%s')", pActualFilename);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartStream(): FileOpen failed ('%s')", pActualFilename));
		return(SOUND_ERROR);
	}

	UINT32 uiFileSize = FileGetSize(hFile);
	if (uiFileSize == 0)
	{
		FileClose(hFile);
		return(SOUND_ERROR);
	}

	// Fast chunked path for uncompressed PCM WAV (avoids 150-200MB RAM spike & frame stall on music changes)
	SDL_AudioSpec wavSpec = {};
	UINT32 uiDataOffset = 0, uiDataSize = 0, uiBytesPerSec = 0;
	if (SoundParsePcmWavHeader(hFile, uiFileSize, &wavSpec, &uiDataOffset, &uiDataSize, &uiBytesPerSec))
	{
		SoundCloseChannelStreamFile(uiChannel);
		if (pSoundList[uiChannel].hStream != NULL)
		{
			SDL_DestroyAudioStream(pSoundList[uiChannel].hStream);
			pSoundList[uiChannel].hStream = NULL;
		}

		pSoundList[uiChannel].hStream = SDL_CreateAudioStream(&wavSpec, NULL);
		if (pSoundList[uiChannel].hStream == NULL ||
		    !SDL_BindAudioStream(g_SDL3AudioDevice, pSoundList[uiChannel].hStream))
		{
			if (pSoundList[uiChannel].hStream != NULL)
			{
				SDL_DestroyAudioStream(pSoundList[uiChannel].hStream);
				pSoundList[uiChannel].hStream = NULL;
			}
			FileClose(hFile);
			SoundLog((CHAR8 *)String(" ERROR in SoundStartStream(): SDL3 stream bind failed ('%s'): %s", pActualFilename, SDL_GetError()));
			return(SOUND_ERROR);
		}

		pSoundList[uiChannel].fLooping = FALSE;
		UINT32 uiLoops = 1;
		if ((pParms != NULL) && (pParms->uiLoop != SOUND_PARMS_DEFAULT))
		{
			if (pParms->uiLoop == 0)
				pSoundList[uiChannel].fLooping = TRUE;
			else
				uiLoops = pParms->uiLoop;
		}

		UINT32 uiTargetQueued = uiBytesPerSec * 2u;
		if (uiTargetQueued < 262144u)  uiTargetQueued = 262144u;
		if (uiTargetQueued > 4194304u) uiTargetQueued = 4194304u;

		FileSeek(hFile, uiDataOffset, FILE_SEEK_FROM_START);
		pSoundList[uiChannel].hStreamFile          = hFile;
		pSoundList[uiChannel].uiStreamDataOffset   = uiDataOffset;
		pSoundList[uiChannel].uiStreamDataSize     = uiDataSize;
		pSoundList[uiChannel].uiStreamBytesFed     = 0;
		pSoundList[uiChannel].uiStreamLoopsLeft    = uiLoops;
		pSoundList[uiChannel].uiStreamTargetQueued = uiTargetQueued;

		// Pre-fill initial chunks (up to ~1MB) so audio starts immediately without stalling.
		SoundPumpStream(uiChannel);
		SoundPumpStream(uiChannel);

		DBGC(0, "[SND] SoundStartStream: chunked WAV '%s' data=%u freq=%d ch=%d targetQ=%u",
		     pActualFilename, (unsigned)uiDataSize, wavSpec.freq, wavSpec.channels, (unsigned)uiTargetQueued);
		return SoundStartOpenedStream(uiChannel, pParms, pActualFilename);
	}

	FileSeek(hFile, 0, FILE_SEEK_FROM_START);
	void *pBuffer = MemAlloc(uiFileSize);
	if (!pBuffer)
	{
		FileClose(hFile);
		return(SOUND_ERROR);
	}

	UINT32 uiBytesRead = 0;
	FileRead(hFile, pBuffer, uiFileSize, &uiBytesRead);
	FileClose(hFile);

	DBGC(0, "[SND] SoundStartStream: read %u bytes, calling FromBuffer", (unsigned)uiBytesRead);
	UINT32 uiRet = SoundStartStreamFromBuffer(pBuffer, uiBytesRead, uiChannel, pParms, pActualFilename);
	DBGC(0, "[SND] SoundStartStream: FromBuffer returned %u", (unsigned)uiRet);
	MemFree(pBuffer);
	return uiRet;
}

UINT32 SoundStartStreamFromBuffer(const void *soundData, UINT32 size, UINT32 channel, SOUNDPARMS *params, const char *name)
{
	if (!fSoundSystemInit || g_SDL3AudioDevice == 0)
		return SOUND_ERROR;

	if (pSoundList[channel].hStream != NULL)
	{
		SoundCloseChannelStreamFile(channel);
		SDL_DestroyAudioStream(pSoundList[channel].hStream);
		pSoundList[channel].hStream = NULL;
	}

	SDL_AudioSpec wavSpec;
	Uint8 *wavBuf = NULL;
	Uint32 wavLen = 0;
	UINT8 *pConvWav = NULL;
	UINT32 uiConvWavSize = 0;
	const void *pcmSource = soundData;
	UINT32 uiPcmSize = size;
	if (soundData != NULL && SoundIsCompressedBuffer(soundData, size))
	{
		pConvWav = SoundDecodeCompressedToWav(soundData, size, &uiConvWavSize);
		if (pConvWav == NULL)
		{
			SoundLog((CHAR8 *)String(" ERROR in SoundStartStreamFromBuffer(): failed to decode compressed audio ('%s')", name ? name : "?"));
			return SOUND_ERROR;
		}
		pcmSource = pConvWav;
		uiPcmSize = uiConvWavSize;
	}
	SDL_IOStream *io = SDL_IOFromConstMem(pcmSource, (size_t)uiPcmSize);
	if (!SDL_LoadWAV_IO(io, true, &wavSpec, &wavBuf, &wavLen))
	{
		if (pConvWav != NULL) MemFree(pConvWav);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartStreamFromBuffer(): SDL_LoadWAV_IO failed ('%s'): %s", name, SDL_GetError()));
		return SOUND_ERROR;
	}
	if (pConvWav != NULL) MemFree(pConvWav);
	DBGC(0, "[SND] SoundStartStreamFromBuffer: WAV loaded '%s' len=%u freq=%d ch=%d fmt=0x%x", name ? name : "?", (unsigned)wavLen, (int)wavSpec.freq, (int)wavSpec.channels, (unsigned)wavSpec.format);

	pSoundList[channel].hStream = SDL_CreateAudioStream(&wavSpec, NULL);
	if (pSoundList[channel].hStream == NULL)
	{
		SDL_free(wavBuf);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartStreamFromBuffer(): SDL_CreateAudioStream failed ('%s')", name));
		return SOUND_ERROR;
	}
	DBGC(0, "[SND] SoundStartStreamFromBuffer: stream created, binding dev=%u", (unsigned)g_SDL3AudioDevice);

	if (!SDL_BindAudioStream(g_SDL3AudioDevice, pSoundList[channel].hStream))
	{
		SDL_DestroyAudioStream(pSoundList[channel].hStream);
		pSoundList[channel].hStream = NULL;
		SDL_free(wavBuf);
		SoundLog((CHAR8 *)String(" ERROR in SoundStartStreamFromBuffer(): SDL_BindAudioStream failed ('%s')", name));
		return SOUND_ERROR;
	}
	DBGC(0, "[SND] SoundStartStreamFromBuffer: bound, queueing %d loops", 1);

	// Loop handling
	int loops = 1;
	if ((params != NULL) && (params->uiLoop != SOUND_PARMS_DEFAULT))
	{
		if (params->uiLoop == 0)
		{
			pSoundList[channel].fLooping = TRUE;
			loops = 16;
		}
		else
		{
			loops = (int)params->uiLoop;
		}
	}

	DBGC(0, "[SND] SoundStartStreamFromBuffer: putting %d*%u bytes", loops, (unsigned)wavLen);
	for (int i = 0; i < loops; ++i)
	{
		SDL_PutAudioStreamData(pSoundList[channel].hStream, wavBuf, (int)wavLen);
	}
	SDL_free(wavBuf);
	DBGC(0, "[SND] SoundStartStreamFromBuffer: finalizing");
	return SoundStartOpenedStream(channel, params, name);
}

UINT32 SoundStartOpenedStream(UINT32 uiChannel, SOUNDPARMS *pParms, const char *pName)
{
	(void)pName;
	UINT32 uiSoundID;

	if (pSoundList[uiChannel].hStream == NULL)
		return SOUND_ERROR;

	// Volume
	UINT32 uiVol = guiSoundDefaultVolume;
	if ((pParms != NULL) && (pParms->uiVolume != SOUND_PARMS_DEFAULT))
		uiVol = __min(pParms->uiVolume, MAX_VOLUME);

	SDL_SetAudioStreamGain(pSoundList[uiChannel].hStream, (float)uiVol / 127.0f);
	pSoundList[uiChannel].uiFMODChannel = uiVol;
	pSoundList[uiChannel].uiFadeVolume = (pParms != NULL && pParms->uiVolume != SOUND_PARMS_DEFAULT) ? pParms->uiVolume : guiSoundDefaultVolume;

	// Priority
	if (pParms)
		pSoundList[uiChannel].uiPriority = pParms->uiPriority;
	else
		pSoundList[uiChannel].uiPriority = SOUND_PARMS_DEFAULT;

	// Callback at end of playback
	if ((pParms != NULL) &&
	    (pParms->EOSCallback != NULL) &&
	    ((uintptr_t)pParms->EOSCallback != (uintptr_t)SOUND_PARMS_DEFAULT) &&
	    ((uintptr_t)pParms->EOSCallback != (uintptr_t)-1))
	{
		pSoundList[uiChannel].EOSCallback = pParms->EOSCallback;
		pSoundList[uiChannel].pCallbackData = pParms->pCallbackData;
	}
	else
	{
		pSoundList[uiChannel].EOSCallback = NULL;
		pSoundList[uiChannel].pCallbackData = NULL;
	}

	// Other stuff
	uiSoundID = SoundGetUniqueID();
	pSoundList[uiChannel].uiSoundID = uiSoundID;
	pSoundList[uiChannel].uiTimeStamp = GetTickCount();
	pSoundList[uiChannel].uiFadeVolume = uiVol;
	pSoundList[uiChannel].uiSample = (UINT32)-1;

	return(uiSoundID);
}

// ------------------------
// Callbacks implementation
// ========================
static void * F_CALLBACKAPI SoundFileOpen(const STR8 pName)
{
	return((void*)FileOpen(pName, FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE));
}

static void F_CALLBACKAPI SoundFileClose(void *uiHandle)
{
	FileClose((uintptr_t)uiHandle);
}

static INT F_CALLBACKAPI SoundFileRead(void *pBuffer, INT iSize, void *uiHandle)
{
	UINT32 uiActuallyRead;

	FileRead((uintptr_t)uiHandle, pBuffer, iSize, &uiActuallyRead);
	return(uiActuallyRead);
}

static INT F_CALLBACKAPI SoundFileSeek(void *uiHandle, INT iPos, signed char cMode)
{
	UINT8	uiHow;

	switch(cMode)
	{
	case SEEK_END:
		uiHow = FILE_SEEK_FROM_END;
		break;
	case SEEK_CUR:
		uiHow = FILE_SEEK_FROM_CURRENT;
		break;
	default:
		uiHow = FILE_SEEK_FROM_START;
	}

	return(!FileSeek((uintptr_t)uiHandle, iPos, uiHow));
}

static INT F_CALLBACKAPI SoundFileTell(void *uiHandle)
{
	return(FileGetPos((uintptr_t)uiHandle));
}

//*******************************************************************************
// SoundGetUniqueID
//
//		Returns a unique ID number with every call. Basically it's just a 32-bit
// static value that is incremented each time.
//
//*******************************************************************************
UINT32 SoundGetUniqueID(void)
{
static UINT32 uiNextID=0;

	if(uiNextID==NO_SAMPLE)
		uiNextID++;

	return(uiNextID++);
}

//*******************************************************************************
// SoundPlayStreamed
//
//		Returns TRUE/FALSE whether a sound file should be played as a streamed
//	sample, or loaded into the cache. The decision is based on the size of the
//	file compared to the guiSoundCacheThreshold.
//
//	Returns:	TRUE if it should be streamed, FALSE if loaded.
//
//*******************************************************************************
BOOLEAN SoundPlayStreamed(STR pFilename)
{
HWFILE hDisk;
UINT32 uiFilesize;

	if((hDisk=FileOpen(pFilename, FILE_ACCESS_READ, FALSE))!=0)
	{
		uiFilesize=FileGetSize(hDisk);
		FileClose(hDisk);
		return(uiFilesize >= guiSoundCacheThreshold);
	}

	return(FALSE);
}

//*******************************************************************************
// SoundStopIndex
//
//		Stops a sound referred to by it's slot number. This function is the only
//	one that should be deallocating sample handles. The random sounds have to have
//	their counters maintained, and using this as the central function ensures
//	that they stay in sync.
//
//	Returns:	TRUE if the sample was stopped, FALSE if it could not be found.
//
//*******************************************************************************
BOOLEAN SoundStopIndex(UINT32 uiChannel)
{
UINT32 uiSample;

	if(fSoundSystemInit)
	{
		if(uiChannel!=NO_SAMPLE)
		{
			if(pSoundList[uiChannel].hStream!=NULL)
			{
				SoundCloseChannelStreamFile(uiChannel);
				SDL_DestroyAudioStream(pSoundList[uiChannel].hStream);
				pSoundList[uiChannel].hStream = NULL;

			 uiSample=pSoundList[uiChannel].uiSample;

				// if this was a random sample, decrease the iteration count
				if ( (uiSample != -1) && (pSampleList[uiSample].uiFlags&SAMPLE_RANDOM) )
					pSampleList[uiSample].uiInstances--;

				if (pSoundList[uiChannel].EOSCallback != NULL &&
				    ((uintptr_t)pSoundList[uiChannel].EOSCallback != (uintptr_t)SOUND_PARMS_DEFAULT) &&
				    ((uintptr_t)pSoundList[uiChannel].EOSCallback != (uintptr_t)-1))
				{
					pSoundList[uiChannel].EOSCallback(pSoundList[uiChannel].pCallbackData);
				}

				if (!pSoundList[uiChannel].fLooping && (uiSample < SOUND_MAX_CACHED) && !SoundSampleIsInUse(uiChannel))
					SoundRemoveSampleFlags(uiSample, SAMPLE_LOCKED);

				memset(&pSoundList[uiChannel], 0, sizeof(SOUNDTAG));
			}

			return(TRUE);
		}
	}

	return(FALSE);
}

// FUNCTIONS TO SET / RESET SAMPLE FLAGS
void SoundSetSampleFlags( UINT32 uiSample, UINT32 uiFlags )
{
	// CHECK FOR VALID SAMPLE
	if (uiSample < SOUND_MAX_CACHED && (pSampleList[ uiSample ].uiFlags&SAMPLE_ALLOCATED))
	{
		// SET
		pSampleList[uiSample].uiFlags |= uiFlags;
	}
}

void SoundRemoveSampleFlags( UINT32 uiSample, UINT32 uiFlags )
{
	// CHECK FOR VALID SAMPLE
	if (uiSample < SOUND_MAX_CACHED && (pSampleList[ uiSample ].uiFlags&SAMPLE_ALLOCATED))
	{
		//REMOVE
		pSampleList[uiSample].uiFlags &= (~uiFlags);
	}
}

//*******************************************************************************
// SoundSampleIsInUse
//
//	Returns:	TRUE if the sample index is currently being played by the system.
//
//*******************************************************************************
BOOLEAN SoundSampleIsInUse(UINT32 uiSample)
{
UINT32 uiCount;

	for(uiCount=0; uiCount < SOUND_MAX_CHANNELS; uiCount++)
	{
		if((pSoundList[uiCount].uiSample==uiSample) && SoundIsPlaying(uiCount))
			return(TRUE);
	}

	return(FALSE);
}

//*****************************************************************************************
// SoundLog
//	Writes string into log file
//
// Returns nothing
//
// Created:	10.12.2005 Lesh
//*****************************************************************************************
void SoundLog(CHAR8 *strMessage)
{
	static struct SoundLog {
		sgp::Logger_ID id;
		SoundLog() {
			id = sgp::Logger::instance().createLogger();
			sgp::Logger::instance().connectFile(id, SndDebugFileName, true, sgp::Logger::FLUSH_ON_DELETE);
		}
	} s_SoundLog;
	SGP_LOG(s_SoundLog.id, vfs::String::widen(strMessage,strlen(strMessage)));
}
