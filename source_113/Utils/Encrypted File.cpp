	#include "Encrypted File.h"
	#include "FileMan.h"
	#include "DEBUG.H"

	#include <language.hpp>
	#include <windows.h>

	// Convert a BuKa "cp1251 in a 16-bit cell" string to real Unicode in place.
	// Only strings made purely of 0x00..0xFF cells are touched: a file that is
	// already real Unicode (e.g. Data\binarydata\AIMBIOS.EDT with 0x04xx codes)
	// is left alone. Uses the OS code page table, so Ё/№/typographic quotes are
	// mapped exactly like the original BuKa build did.
	static void ConvertCp1251CellsToUnicode(STR16 pString, UINT32 uiLen)
	{
		UINT32 i;

		for(i = 0; i < uiLen && pString[i] != 0; ++i)
		{
			if( pString[i] > 0xFF )
			{
				return; // real Unicode already
			}
		}

		for(i = 0; i < uiLen && pString[i] != 0; ++i)
		{
			wchar_t wc = pString[i];
			if( wc < 0x80 )
			{
				continue; // plain ASCII
			}

			CHAR8 c = (CHAR8)wc;
			wchar_t out = wc;
			if( MultiByteToWideChar( 1251, 0, &c, 1, &out, 1 ) == 1 )
			{
				pString[i] = out;
			}
		}
	}

// anv: for selecting random line
#include "random.h"

// anv: loading random line from the file
BOOLEAN LoadEncryptedDataFromFileRandomLine(STR pFileName, STR16 pDestString, UINT32 uiSeekAmount)
{
	HWFILE		hFile;	
	UINT32		uiBytesRead;
	UINT32		uiSeekFrom;
 
	hFile = FileOpen(pFileName, FILE_ACCESS_READ, FALSE);
	if ( !hFile )
	{
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed to FileOpen");
		return( FALSE );
	}

	uiSeekFrom = Random( ( FileGetSize(hFile) / uiSeekAmount ) - 1 );

	if ( FileSeek( hFile, uiSeekFrom * uiSeekAmount, FILE_SEEK_FROM_START ) == FALSE )
	{
		FileClose(hFile);
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed FileSeek");
		return( FALSE );
	}

	if( !FileRead( hFile, pDestString, uiSeekAmount, &uiBytesRead) )
	{
		FileClose(hFile);
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed FileRead");
		return( FALSE );
	}

	DecodeString(pDestString, uiSeekAmount);

	FileClose(hFile);
	return(TRUE);
}

BOOLEAN LoadEncryptedDataFromFile(STR pFileName, STR16 pDestString, UINT32 uiSeekFrom, UINT32 uiSeekAmount)
{
	HWFILE		hFile;	
	UINT32		uiBytesRead;


	hFile = FileOpen(pFileName, FILE_ACCESS_READ, FALSE);
	if ( !hFile )
	{
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed to FileOpen");
		return( FALSE );
	}

	if ( FileSeek( hFile, uiSeekFrom, FILE_SEEK_FROM_START ) == FALSE )
	{
		FileClose(hFile);
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed FileSeek");
		return( FALSE );
	}

	if( !FileRead( hFile, pDestString, uiSeekAmount, &uiBytesRead) )
	{
		FileClose(hFile);
		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "LoadEncryptedDataFromFile: Failed FileRead");
		return( FALSE );
	}



	//// Decrement, by 1, any value > 32
	//for(i=0; (i<uiSeekAmount) && (pDestString[i] != 0); i++ )
	//{
	//	if( pDestString[i] > 33 )
	//		pDestString[i] -= 1;		
	//	

	//}

	DecodeString(pDestString, uiSeekAmount);

	FileClose(hFile);
	return(TRUE);
}


void DecodeString(STR16 pDestString, UINT32 uiSeekAmount)
{
	UINT32		i;

	// Decrement, by 1, any value > 32
	for(i=0; (i<uiSeekAmount) && (pDestString[i] != 0); i++ )
	{
		if( pDestString[i] > 33 )
			pDestString[i] -= 1;	

	}

	// ── Russian (Buka) EDT files: cp1251 bytes packed into 16-bit cells ──────
	// Every BuKa .EDT keeps a single-byte cp1251 character in the LOW byte of a
	// wchar_t cell (0xCF, not 0x041F), so after the shift-1 decode the string
	// still reads as Latin-1: 'Ïøæîý öïñïùï'. The original BuKa exe converted
	// those cells to real Unicode on read; we do the same here so that every
	// consumer (dialogue, e-mail, quests, IMP, NPC data) gets Cyrillic.
	// Already-Unicode files (e.g. Data\binarydata\AIMBIOS.EDT, real 0x04xx
	// codepoints) pass through untouched - ToRussian only remaps 0x80..0xFF.
	if( g_lang == i18n::Lang::ru )
	{
		ConvertCp1251CellsToUnicode( pDestString, uiSeekAmount );
	}
}
