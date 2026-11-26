	#include "types.h"
	#include "Music Control.h"
	#include "soundman.h"
	#include "random.h"
	#include "jascreens.h"
	#include "Overhead.h"
	#include "Timer Control.h"
	#include "strategicmap.h"
	#include "DebugConsole.h"

#include "Overhead Types.h"
#include <Game Clock.h>

static UINT32 uiMusicHandle = NO_SAMPLE;
static BOOLEAN fMusicPlaying = FALSE;

static BOOLEAN fMusicFadingOut = FALSE;
static BOOLEAN fMusicFadingIn = FALSE;
static UINT32 uiMusicVolume = 50;

static BOOLEAN gfMusicEnded = FALSE;

static UINT8 gubMusicMode = 0;

static UINT8 gubOldMusicMode = 0;

static INT8 gbVictorySongCount = 0;
static INT8 gbDeathSongCount = 0;

static BOOLEAN gfUseCreatureMusic = FALSE;

static INT8 gbFadeSpeed = 1;

static BOOLEAN gfDontRestartSong = FALSE;


// Original music and their hardcoded paths
enum MusicList
{
	MARIMBAD2_MUSIC,
	MARIMBAD2_A_MUSIC,
	MARIMBAD2_B_MUSIC,
	MARIMBAD2_C_MUSIC,
	MENUMIX_MUSIC,
	MENUMIX_2_MUSIC,
	NOTHING_A_MUSIC,
	NOTHING_B_MUSIC,
	NOTHING_C_MUSIC,
	NOTHING_D_MUSIC,
	NOTHING_E_MUSIC,
	NOTHING_F_MUSIC,
	NOTHING_G_MUSIC,
	NOTHING_H_MUSIC,
	TENSOR_A_MUSIC,
	TENSOR_B_MUSIC,
	TENSOR_C_MUSIC,
	TENSOR_D_MUSIC,
	TENSOR_E_MUSIC,
	TENSOR_F_MUSIC,
	TRIUMPH_MUSIC,
	TRIUMPH_2_MUSIC,
	TRIUMPH_3_MUSIC,
	TRIUMPH_4_MUSIC,
	DEATH_MUSIC,
	BATTLE_A_MUSIC,
	BATTLE_B_MUSIC, //same as tensor B
	CREEPY_MUSIC,
	CREATURE_BATTLE_MUSIC,
	MUSIC_DIR,
	NUM_MUSIC
};

CHAR8* szMusicList[NUM_MUSIC] =
{
	"MUSIC\\marimbad 2",
	"MUSIC\\marimbad 2 A",
	"MUSIC\\marimbad 2 B",
	"MUSIC\\marimbad 2 C",
	"MUSIC\\menumix1",
	"MUSIC\\menumix1 2",
	"MUSIC\\nothing A",
	"MUSIC\\nothing B",
	"MUSIC\\nothing C",
	"MUSIC\\nothing D",
	"MUSIC\\nothing E",
	"MUSIC\\nothing F",
	"MUSIC\\nothing G",
	"MUSIC\\nothing H",
	"MUSIC\\tensor A",
	"MUSIC\\tensor B",
	"MUSIC\\tensor C",
	"MUSIC\\tensor D",
	"MUSIC\\tensor E",
	"MUSIC\\tensor F",
	"MUSIC\\triumph",
	"MUSIC\\triumph 2",
	"MUSIC\\triumph 3",
	"MUSIC\\triumph 4",
	"MUSIC\\death",
	"MUSIC\\battle A",
	"MUSIC\\battle B",
	"MUSIC\\creepy",
	"MUSIC\\creature battle",
	"MUSIC",
};


std::vector<STR> MusicLists[MAX_MUSIC];

static void AddMusicToList(STR fileName, NewMusicList mode)
{
	UINT8 constexpr buf = 64;
	CHAR8 musicFile[buf];

	if (SoundFileExists(fileName, musicFile))
	{
		STR music = (STR)MemAlloc(buf * sizeof(CHAR8));
		Assert(music);
		memset(music, 0, sizeof(CHAR8) * buf);
		strcpy(music, musicFile);

		MusicLists[mode].push_back(music);
	}
}

void InitializeMusicLists()
{
	UINT8 constexpr buf = 64;
	CHAR8 fileName[buf];

	struct MusicAssignment
	{
		MusicList    track;
		NewMusicList playlist;
	};

	static const MusicAssignment kBaseTracks[] =
	{
		{ MENUMIX_MUSIC,         MUSICLIST_MAIN_MENU },
		{ MENUMIX_2_MUSIC,       MUSICLIST_MAIN_MENU },

		{ MARIMBAD2_MUSIC,       MUSICLIST_LAPTOP },
		{ MARIMBAD2_A_MUSIC,     MUSICLIST_LAPTOP },
		{ MARIMBAD2_B_MUSIC,     MUSICLIST_LAPTOP },
		{ MARIMBAD2_C_MUSIC,     MUSICLIST_LAPTOP },

		{ NOTHING_A_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_B_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_C_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_D_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_E_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_F_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_G_MUSIC,       MUSICLIST_TACTICAL_NOTHING },
		{ NOTHING_H_MUSIC,       MUSICLIST_TACTICAL_NOTHING },

		{ TENSOR_A_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },
		{ TENSOR_B_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },
		{ TENSOR_C_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },
		{ TENSOR_D_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },
		{ TENSOR_E_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },
		{ TENSOR_F_MUSIC,        MUSICLIST_TACTICAL_ENEMYPRESENT },

		{ BATTLE_A_MUSIC,        MUSICLIST_TACTICAL_BATTLE },
		{ TENSOR_D_MUSIC,        MUSICLIST_TACTICAL_BATTLE },
		{ TENSOR_E_MUSIC,        MUSICLIST_TACTICAL_BATTLE },
		{ TENSOR_F_MUSIC,        MUSICLIST_TACTICAL_BATTLE },

		{ TRIUMPH_MUSIC,         MUSICLIST_TACTICAL_VICTORY },
		{ TRIUMPH_2_MUSIC,       MUSICLIST_TACTICAL_VICTORY },
		{ TRIUMPH_3_MUSIC,       MUSICLIST_TACTICAL_VICTORY },
		{ TRIUMPH_4_MUSIC,       MUSICLIST_TACTICAL_VICTORY },

		{ DEATH_MUSIC,           MUSICLIST_TACTICAL_DEATH },
		{ CREEPY_MUSIC,          MUSICLIST_TACTICAL_CREEPY },
		{ CREATURE_BATTLE_MUSIC, MUSICLIST_TACTICAL_CREEPY_BATTLE },
	};

	for (const MusicAssignment& entry : kBaseTracks)
	{
		AddMusicToList(szMusicList[entry.track], entry.playlist);
	}

	if (SoundFileExists(szMusicList[BATTLE_B_MUSIC], fileName))
	{
		AddMusicToList(szMusicList[BATTLE_B_MUSIC], MUSICLIST_TACTICAL_BATTLE);
	}
	else
	{
		AddMusicToList(szMusicList[TENSOR_B_MUSIC], MUSICLIST_TACTICAL_BATTLE);
	}


	// Read music files into list
	for (size_t j = MUSICLIST_MAIN_MENU; j < MAX_MUSIC; j++)
	{
		STR baseFilename;
		switch (j)
		{
		case MUSICLIST_MAIN_MENU:
			baseFilename = "MUSIC\\Mainmenu_";
			break;
		case MUSICLIST_LAPTOP:
			baseFilename = "MUSIC\\Laptop_";
			break;
		case MUSICLIST_TACTICAL_NOTHING:
			baseFilename = "MUSIC\\Tactical_";
			break;
		case MUSICLIST_TACTICAL_ENEMYPRESENT:
			baseFilename = "MUSIC\\Enemy_";
			break;
		case MUSICLIST_TACTICAL_BATTLE:
			baseFilename = "MUSIC\\Battle_";
			break;
		case MUSICLIST_TACTICAL_ENEMYPRESENT_NIGHT:
			baseFilename = "MUSIC\\EnemyNight_";
			break;
		case MUSICLIST_TACTICAL_BATTLE_NIGHT:
			baseFilename = "MUSIC\\BattleNight_";
			break;
		case MUSICLIST_TACTICAL_VICTORY:
			baseFilename = "MUSIC\\Victory_";
			break;
		case MUSICLIST_TACTICAL_DEATH:
			baseFilename = "MUSIC\\Death_";
			break;
		case MUSICLIST_TACTICAL_CREEPY:
			baseFilename = "MUSIC\\Creepy_";
			break;
		case MUSICLIST_TACTICAL_CREEPY_BATTLE:
			baseFilename = "MUSIC\\CreepyBattle_";
			break;
		default:
			break;
		}

		for (size_t i = 0; i < 100; i++)
		{
			sprintf(fileName, "%s%02d", baseFilename, (int)i);
			AddMusicToList(fileName, static_cast<NewMusicList>(j));
		}
	}

	DBGC(0, "[MUSIC] playlists: menu=%zu laptop=%zu nothing=%zu enemy=%zu battle=%zu victory=%zu death=%zu creepy=%zu creepyBattle=%zu",
	     MusicLists[MUSICLIST_MAIN_MENU].size(),
	     MusicLists[MUSICLIST_LAPTOP].size(),
	     MusicLists[MUSICLIST_TACTICAL_NOTHING].size(),
	     MusicLists[MUSICLIST_TACTICAL_ENEMYPRESENT].size(),
	     MusicLists[MUSICLIST_TACTICAL_BATTLE].size(),
	     MusicLists[MUSICLIST_TACTICAL_VICTORY].size(),
	     MusicLists[MUSICLIST_TACTICAL_DEATH].size(),
	     MusicLists[MUSICLIST_TACTICAL_CREEPY].size(),
	     MusicLists[MUSICLIST_TACTICAL_CREEPY_BATTLE].size());
}

void ShutdownMusicLists()
{
	for (size_t mode = 0; mode < MAX_MUSIC; ++mode)
	{
		for (STR entry : MusicLists[mode])
		{
			if (entry)
				MemFree(entry);
		}
		MusicLists[mode].clear();
	}
}

static STR PickRandomSongFromList(NewMusicList mode)
{
	const size_t count = MusicLists[mode].size();
	if (count == 0)
	{
		return NULL;
	}

	static size_t s_lastIndex[MAX_MUSIC];
	static bool   s_hasLast[MAX_MUSIC] = {};

	size_t idx = Random((UINT32)count);
	if (count > 1 && s_hasLast[mode] && idx == s_lastIndex[mode])
	{
		idx = (idx + 1 + Random((UINT32)(count - 1))) % count;
	}
	s_lastIndex[mode] = idx;
	s_hasLast[mode] = true;
	return MusicLists[mode][idx];
}


BOOLEAN StartMusicBasedOnMode(void);
void DoneFadeOutDueToEndMusic(void);
void MusicStopCallback(void *pData);
BOOLEAN MusicStop(void);
BOOLEAN MusicFadeOut(void);
BOOLEAN MusicFadeIn(void);


//********************************************************************************
// MusicPlay
//
//		Starts up one of the tunes in the music list.
//
//	Returns:	TRUE if the music was started, FALSE if an error occurred
//
//********************************************************************************
static BOOLEAN MusicPlay(STR zFileName)
{
	if (!zFileName)
	{
		return FALSE;
	}

	SOUNDPARMS spParms;

	if (fMusicPlaying)
		MusicStop();

	memset(&spParms, 0xff, sizeof(SOUNDPARMS));
	spParms.uiPriority = PRIORITY_MAX;
	spParms.uiVolume = 0;
	spParms.uiLoop = 1;
	spParms.EOSCallback = MusicStopCallback;
	spParms.pCallbackData = NULL;

	uiMusicHandle = SoundPlayStreamedFile(zFileName, &spParms);
	if (uiMusicHandle != SOUND_ERROR)
	{

		gfMusicEnded = FALSE;
		fMusicPlaying = TRUE;
		MusicFadeIn();
		return TRUE;
	}

	return FALSE;
}

BOOLEAN MusicPlay(NewMusicList mode, UINT8 songIndex)
{
	if (mode >= MAX_MUSIC || songIndex >= MusicLists[mode].size())
	{
		return FALSE;
	}

	return MusicPlay(MusicLists[mode][songIndex]);
}

//********************************************************************************
// MusicSetVolume
//
//		Sets the volume on the currently playing music.
//
//	Returns:	TRUE if the volume was set, FALSE if an error occurred
//
//********************************************************************************
BOOLEAN MusicSetVolume(UINT32 uiVolume)
{
	INT32 uiOldMusicVolume = uiMusicVolume;

	// WANNE: We want music in windowed mode
	//if( 1==iScreenMode ) /* on Windowed mode, skip the music? was coded for WINDOWED_MODE that way...*/
	//return FALSE;

	uiMusicVolume = __min(uiVolume, 127);

	if(uiMusicHandle != NO_SAMPLE)
	{
		// get volume and if 0 stop music!
		if (uiMusicVolume == 0)
		{
			gfDontRestartSong = TRUE;
			MusicStop();
			return TRUE;
		}

		SoundSetVolume(uiMusicHandle, uiMusicVolume);

		return TRUE;
	}

	// If here, check if we need to re-start music
	// Have we re-started?
	if (uiMusicVolume > 0 && uiOldMusicVolume == 0)
	{
		StartMusicBasedOnMode();
	}

	return FALSE;
}

//********************************************************************************
// MusicGetVolume
//
//		Gets the volume on the currently playing music.
//
//	Returns:	TRUE if the volume was set, FALSE if an error occurred
//
//********************************************************************************
UINT32 MusicGetVolume(void)
{
	return uiMusicVolume;
}

//********************************************************************************
// MusicStop
//
//		Stops the currently playing music.
//
//	Returns:	TRUE if the music was stopped, FALSE if an error occurred
//
//********************************************************************************
static BOOLEAN MusicStop(void)
{
	// WANNE: We want music in windowed mode
	//if( 1==iScreenMode ) /* on Windowed mode, skip the music? was coded for WINDOWED_MODE that way...*/
	//	return(FALSE);

	if(uiMusicHandle != NO_SAMPLE)
	{
		//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, String( "Music Stop %d %d", uiMusicHandle, gubMusicMode ) );

		SoundStop(uiMusicHandle);
		fMusicPlaying = FALSE;
		uiMusicHandle = NO_SAMPLE;
		return TRUE;
	}

	//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, String( "Music Stop %d %d", uiMusicHandle, gubMusicMode ) );
	return FALSE;
}

//********************************************************************************
// MusicFadeOut
//
//		Fades out the current song.
//
//	Returns:	TRUE if the music has begun fading, FALSE if an error occurred
//
//********************************************************************************
static BOOLEAN MusicFadeOut(void)
{
	if(uiMusicHandle != NO_SAMPLE)
	{
		fMusicFadingOut = TRUE;
		return TRUE;
	}
	return FALSE;
}

//********************************************************************************
// MusicFadeIn
//
//		Fades in the current song.
//
//	Returns:	TRUE if the music has begun fading in, FALSE if an error occurred
//
//********************************************************************************
static BOOLEAN MusicFadeIn(void)
{
	if(uiMusicHandle != NO_SAMPLE)
	{
		fMusicFadingIn = TRUE;
		return TRUE;
	}
	return FALSE;
}

//********************************************************************************
// MusicPoll
//
//		Handles any maintenance the music system needs done. Should be polled from
//	the main loop, or somewhere with a high frequency of calls.
//
//	Returns:	TRUE always
//
//********************************************************************************
BOOLEAN MusicPoll(BOOLEAN /*fForce*/)
{
	//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll");

	// WANNE: We want music in windowed mode
	//if( 1==iScreenMode ) /* on Windowed mode, skip the music? was coded for WINDOWED_MODE that way...*/
	//	return(TRUE);

	INT32 iVol;

	//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: SoundServiceStreams ");
	SoundServiceStreams();
	//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: SoundServiceRandom ");
	SoundServiceRandom();

	//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: Handle Sound every sound overhead time");
	// Handle Sound every sound overhead time....
	if (COUNTERDONE(MUSICOVERHEAD))
	{
		//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: Reset counter");
		// Reset counter
		RESETCOUNTER(MUSICOVERHEAD);

		if (fMusicFadingIn)
		{
			//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: music fading in");
			if(uiMusicHandle != NO_SAMPLE)
			{
				iVol = SoundGetVolume(uiMusicHandle);
				iVol = __min( (INT32)uiMusicVolume, iVol+gbFadeSpeed );
				SoundSetVolume(uiMusicHandle, iVol);
				if(iVol == (INT32)uiMusicVolume)
				{
					fMusicFadingIn = FALSE;
					gbFadeSpeed = 1;
				}
			}
		}
		else if (fMusicFadingOut)
		{
			//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: music fading out");
			if(uiMusicHandle != NO_SAMPLE)
			{
				iVol = SoundGetVolume(uiMusicHandle);
				iVol = (iVol >=1)? iVol-gbFadeSpeed : 0;

				iVol = __max( (INT32)iVol, 0 );

				SoundSetVolume(uiMusicHandle, iVol);
				if(iVol == 0)
				{
					MusicStop();
					fMusicFadingOut = FALSE;
					gbFadeSpeed = 1;
				}
			}
		}

		if (gfMusicEnded)
		{
			//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: music ended");
			// OK, based on our music mode, play another!
			//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, String( "Music End Loop %d %d", uiMusicHandle, gubMusicMode ) );

			// If we were in victory mode, change!
			if (gbVictorySongCount == 1 || gbDeathSongCount == 1)
			{
				if (gbDeathSongCount == 1 && guiCurrentScreen == GAME_SCREEN)
				{
					CheckAndHandleUnloadingOfCurrentWorld();
				}

				if (gbVictorySongCount == 1)
				{
					SetMusicMode(MUSIC_TACTICAL_NOTHING);
				}
			}
			else
			{
				if (!gfDontRestartSong)
				{
					//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll: don't restart song, StartMusicBasedOnMode");
					StartMusicBasedOnMode();
				}
			}

			gfMusicEnded = FALSE;
			gfDontRestartSong = FALSE;
		}
	}

	//DebugMsg (TOPIC_JA2,DBG_LEVEL_3,"MusicPoll done");
	return TRUE;
}

static BOOLEAN SetMusicMode(UINT8 ubMusicMode, BOOLEAN fForce)
{
	static INT8 bPreviousMode = 0;

	// OK, check if we want to restore
	if (ubMusicMode == MUSIC_RESTORE)
	{
		if (bPreviousMode == MUSIC_TACTICAL_VICTORY || bPreviousMode == MUSIC_TACTICAL_DEATH)
		{
			bPreviousMode = MUSIC_TACTICAL_NOTHING;
		}
		ubMusicMode = bPreviousMode;
	}
	else
	{
		// Save previous mode...
		bPreviousMode = gubOldMusicMode;
	}

	// if different, start a new music song
	if (fForce || gubOldMusicMode != ubMusicMode)
	{
		// Set mode....
		gubMusicMode = ubMusicMode;

		//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, String( "Music New Mode %d %d", uiMusicHandle, gubMusicMode	) );

		gbVictorySongCount = 0;
		gbDeathSongCount = 0;

		if(uiMusicHandle != NO_SAMPLE)
		{
			// Fade out old music
			MusicFadeOut();
		}
		else
		{
			// Change music!
			StartMusicBasedOnMode();
		}
	}

	gubOldMusicMode = gubMusicMode;

	return TRUE;
}

static BOOLEAN StartMusicBasedOnMode(void)
{
	switch(gubMusicMode)
	{
		case MUSIC_MAIN_MENU:
			// ATE: Don't fade in
			gbFadeSpeed = (INT8)uiMusicVolume;
			MusicPlay(PickRandomSongFromList(MUSICLIST_MAIN_MENU));
			break;

		case MUSIC_LAPTOP:
			gbFadeSpeed = (INT8)uiMusicVolume;
			MusicPlay(PickRandomSongFromList(MUSICLIST_LAPTOP));
			break;

		case MUSIC_TACTICAL_NOTHING:
			// ATE: Don't fade in
			gbFadeSpeed = (INT8)uiMusicVolume;
			if(gfUseCreatureMusic)
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_CREEPY));
			}
			else
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_NOTHING));
			}
			break;

		case MUSIC_TACTICAL_ENEMYPRESENT:
			// ATE: Don't fade in EnemyPresent...
			gbFadeSpeed = (INT8)uiMusicVolume;
			if(gfUseCreatureMusic)
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_CREEPY));
			}
			else if (NightTime() && MusicLists[MUSICLIST_TACTICAL_ENEMYPRESENT_NIGHT].size() > 0)
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_ENEMYPRESENT_NIGHT));
			}
			else
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_ENEMYPRESENT));
			}
			break;

		case MUSIC_TACTICAL_BATTLE:
			// ATE: Don't fade in
			gbFadeSpeed = (INT8)uiMusicVolume;
			if(gfUseCreatureMusic)
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_CREEPY_BATTLE));
			}
			else if (NightTime() && MusicLists[MUSICLIST_TACTICAL_BATTLE_NIGHT].size() > 0)
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_BATTLE_NIGHT));
			}
			else
			{
				MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_BATTLE));
			}
			break;

		case MUSIC_TACTICAL_VICTORY:

			// ATE: Don't fade in EnemyPresent...
			gbFadeSpeed = (INT8)uiMusicVolume;
			MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_VICTORY));
			gbVictorySongCount++;

			if(gfUseCreatureMusic && !gbWorldSectorZ)
			{
				//We just killed all the creatures that just attacked the town.
				gfUseCreatureMusic = FALSE;
			}
			break;

		case MUSIC_TACTICAL_DEATH:

			// ATE: Don't fade in EnemyPresent...
			gbFadeSpeed = (INT8)uiMusicVolume;
			MusicPlay(PickRandomSongFromList(MUSICLIST_TACTICAL_DEATH));
			gbDeathSongCount++;
			break;

		default:
			MusicFadeOut();
			break;
	}

	return TRUE;
}


BOOLEAN SetMusicMode(UINT8 ubMusicMode)
{
	return SetMusicMode(ubMusicMode, FALSE);
}


static void MusicStopCallback(void *pData)
{
	//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, String( "Music EndCallback %d %d", uiMusicHandle, gubMusicMode	) );

	gfMusicEnded = TRUE;
	uiMusicHandle = NO_SAMPLE;

	//DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "Music EndCallback completed" );
}


void SetMusicFadeSpeed(INT8 bFadeSpeed)
{
	gbFadeSpeed = bFadeSpeed;
}

UINT8 GetMusicMode(void)
{
	return gubMusicMode;
}

BOOLEAN UsingCreatureMusic(void)
{
	return gfUseCreatureMusic;
}

void UseCreatureMusic(BOOLEAN fUseCreatureMusic)
{
	if (gfUseCreatureMusic != fUseCreatureMusic)
	{
		// this means a change
		gfUseCreatureMusic = fUseCreatureMusic;
		SetMusicMode(gubMusicMode, TRUE);	// same as before
	}
}

BOOLEAN IsMusicPlaying(void)
{
	return fMusicPlaying;
}

UINT32 GetMusicHandle(void)
{
	return uiMusicHandle;
}

// unused
//void FadeMusicForXSeconds( UINT32 uiDelay )
//{
//	INT16 sNumTimeSteps, sNumVolumeSteps;
//
//	// get # time steps in delay....
//	sNumTimeSteps = (INT16)( uiDelay / 10 );
//
//	// Devide this by music volume...
//	sNumVolumeSteps = (INT16)( uiMusicVolume / sNumTimeSteps );
//
//	// Set fade delay...
//	SetMusicFadeSpeed( (INT8)sNumVolumeSteps );
//}

// unused
//void	DoneFadeOutDueToEndMusic( void )
//{
//	// Quit game....
//	InternalLeaveTacticalScreen( MAINMENU_SCREEN );
//	//SetPendingNewScreen( MAINMENU_SCREEN );
//}


