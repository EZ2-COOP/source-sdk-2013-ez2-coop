//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Mounts game content from other Steam apps by AppID, so gameinfo.txt
//			doesn't need install paths written into it.
//
//			gameinfo.txt describes what to mount in a "ClientFilesystem" block:
//
//				ClientFilesystem
//				{
//					RequiredAppId
//					{
//						"Entropy : Zero 2"	"1583720"
//					}
//
//					ClientSearchPaths
//					{
//						gameinfo_path	"(mod)."			// Relative to the mod folder
//						1583720			"entropyzero2/*"	// Relative to the install folder of that app
//						engine			"hl2"				// Relative to the engine's base directory
//					}
//				}
//
//			Paths are mounted as GAME in the order they are listed. A "(mod)" prefix
//			also mounts the path as MOD and a trailing "*" mounts every subfolder
//			(and every VPK) inside the folder.
//
//			Launch with -skipmount to leave the search paths from the FileSystem
//			block of gameinfo.txt alone.
//
//=============================================================================

#include "cbase.h"
#include "coop_contentmount.h"
#include "filesystem.h"
#include "clientsteamcontext.h"
#include "tier0/icommandline.h"
#include "tier1/utlvector.h"
#include "tier1/utlstring.h"

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

#ifndef NO_STEAM

#define MOD_TOKEN "(mod)"

struct MountEntry_t
{
	CUtlString	m_strPath;
	bool		m_bMod;
};

//-----------------------------------------------------------------------------
// Purpose: Adds every subfolder (and every VPK) matching a wildcard path
//-----------------------------------------------------------------------------
static void AddWildcardEntries( const char *pszWildcardPath, bool bMod, CUtlVector<MountEntry_t> &entries )
{
	char szFolder[MAX_PATH];
	V_strncpy( szFolder, pszWildcardPath, sizeof( szFolder ) );

	char *pszStar = V_strrchr( szFolder, '*' );
	if ( pszStar )
		*pszStar = '\0';

	FileFindHandle_t handle;
	for ( const char *pszName = g_pFullFileSystem->FindFirst( pszWildcardPath, &handle ); pszName; pszName = g_pFullFileSystem->FindNext( handle ) )
	{
		if ( pszName[0] == '.' )
			continue;

		char szFullPath[MAX_PATH];
		if ( g_pFullFileSystem->FindIsDirectory( handle ) )
		{
			V_ComposeFileName( szFolder, pszName, szFullPath, sizeof( szFullPath ) );
		}
		else
		{
			// VPKs are mounted by their base name. Split VPKs (name_000.vpk) are found through name_dir.vpk.
			char szName[MAX_PATH];
			V_strncpy( szName, pszName, sizeof( szName ) );

			int nNameLen = V_strlen( szName );
			if ( nNameLen <= 4 || V_stricmp( szName + nNameLen - 4, ".vpk" ) != 0 )
				continue;

			if ( nNameLen > 8 && V_stricmp( szName + nNameLen - 8, "_dir.vpk" ) == 0 )
			{
				V_strcpy( szName + nNameLen - 8, ".vpk" );
			}
			else if ( nNameLen > 8 && szName[nNameLen - 8] == '_' && V_isdigit( szName[nNameLen - 7] ) && V_isdigit( szName[nNameLen - 6] ) && V_isdigit( szName[nNameLen - 5] ) )
			{
				continue;
			}

			V_ComposeFileName( szFolder, szName, szFullPath, sizeof( szFullPath ) );
		}

		int i = entries.AddToTail();
		entries[i].m_strPath = szFullPath;
		entries[i].m_bMod = bMod;
	}
	g_pFullFileSystem->FindClose( handle );
}

//-----------------------------------------------------------------------------
// Purpose: Checks that every app listed in RequiredAppId is owned and installed
//-----------------------------------------------------------------------------
static bool VerifyRequiredApps( KeyValues *pClientFilesystem, ISteamApps *pSteamApps )
{
	KeyValues *pRequired = pClientFilesystem->FindKey( "RequiredAppId" );
	if ( !pRequired )
		return true;

	bool bSuccess = true;
	for ( KeyValues *pApp = pRequired->GetFirstSubKey(); pApp; pApp = pApp->GetNextKey() )
	{
		AppId_t nAppID = (AppId_t)pApp->GetInt();

		if ( !pSteamApps->BIsSubscribedApp( nAppID ) )
		{
			Warning( "Content mounting: %s (%u) is required but isn't owned on this Steam account.\n", pApp->GetName(), nAppID );
			bSuccess = false;
		}
		else if ( !pSteamApps->BIsAppInstalled( nAppID ) )
		{
			Warning( "Content mounting: %s (%u) is required but isn't installed.\n", pApp->GetName(), nAppID );
			bSuccess = false;
		}
	}

	return bSuccess;
}

//-----------------------------------------------------------------------------
// Purpose: Rebuilds the GAME and MOD search paths from gameinfo.txt's ClientFilesystem block
//-----------------------------------------------------------------------------
bool CoopContentMount_Mount()
{
	if ( CommandLine()->FindParm( "-skipmount" ) )
		return false;

	ISteamApps *pSteamApps = steamapicontext ? steamapicontext->SteamApps() : NULL;
	if ( !pSteamApps )
	{
		Warning( "Content mounting: Steam isn't available, keeping the search paths from gameinfo.txt.\n" );
		return false;
	}

	// The folder gameinfo.txt is in, which is what the engine was launched with -game
	const char *pszGameParm = CommandLine()->ParmValue( "-game", "" );
	if ( !pszGameParm[0] )
		return false;

	char szGameDir[MAX_PATH];
	V_MakeAbsolutePath( szGameDir, sizeof( szGameDir ), pszGameParm );

	KeyValues *pGameInfo = new KeyValues( "GameInfo" );
	KeyValues::AutoDelete autoDelete( pGameInfo );
	if ( !pGameInfo->LoadFromFile( g_pFullFileSystem, "gameinfo.txt", "GAME" ) )
		return false;

	KeyValues *pClientFilesystem = pGameInfo->FindKey( "ClientFilesystem" );
	if ( !pClientFilesystem )
		return false;

	if ( !VerifyRequiredApps( pClientFilesystem, pSteamApps ) )
		return false;

	KeyValues *pSearchPaths = pClientFilesystem->FindKey( "ClientSearchPaths" );
	if ( !pSearchPaths )
		return false;

	// Work out every path first, so a failure can't leave the game with no search paths at all
	CUtlVector<MountEntry_t> entries;
	bool bHasGameDir = false;

	for ( KeyValues *pListing = pSearchPaths->GetFirstSubKey(); pListing; pListing = pListing->GetNextKey() )
	{
		const char *pszKey = pListing->GetName();
		const char *pszLocation = pListing->GetString();

		bool bMod = false;
		if ( V_strnicmp( pszLocation, MOD_TOKEN, V_strlen( MOD_TOKEN ) ) == 0 )
		{
			pszLocation += V_strlen( MOD_TOKEN );
			bMod = true;
		}

		char szPath[MAX_PATH];
		if ( FStrEq( pszKey, "gameinfo_path" ) )
		{
			V_ComposeFileName( szGameDir, pszLocation, szPath, sizeof( szPath ) );
			bHasGameDir = true;
		}
		else if ( FStrEq( pszKey, "engine" ) )
		{
			V_strncpy( szPath, pszLocation, sizeof( szPath ) );
		}
		else if ( pszKey[0] >= '0' && pszKey[0] <= '9' )
		{
			AppId_t nAppID = (AppId_t)atoi( pszKey );

			char szInstallDir[MAX_PATH];
			if ( !pSteamApps->BIsAppInstalled( nAppID ) || pSteamApps->GetAppInstallDir( nAppID, szInstallDir, sizeof( szInstallDir ) ) == 0 )
			{
				Warning( "Content mounting: app %u isn't installed, skipping \"%s\".\n", nAppID, pszLocation );
				continue;
			}

			V_ComposeFileName( szInstallDir, pszLocation, szPath, sizeof( szPath ) );
		}
		else
		{
			Warning( "Content mounting: unknown search path type \"%s\".\n", pszKey );
			continue;
		}

		if ( V_strrchr( szPath, '*' ) )
		{
			AddWildcardEntries( szPath, bMod, entries );
		}
		else
		{
			int i = entries.AddToTail();
			entries[i].m_strPath = szPath;
			entries[i].m_bMod = bMod;
		}
	}

	if ( !bHasGameDir )
	{
		Warning( "Content mounting: ClientSearchPaths has no gameinfo_path entry, keeping the search paths from gameinfo.txt.\n" );
		return false;
	}

	g_pFullFileSystem->RemoveSearchPaths( "GAME" );
	g_pFullFileSystem->RemoveSearchPaths( "MOD" );

	FOR_EACH_VEC( entries, i )
	{
		g_pFullFileSystem->AddSearchPath( entries[i].m_strPath, "GAME" );
		if ( entries[i].m_bMod )
			g_pFullFileSystem->AddSearchPath( entries[i].m_strPath, "MOD" );

		DevMsg( "Content mounting: %s%s\n", entries[i].m_strPath.Get(), entries[i].m_bMod ? " (MOD)" : "" );
	}

	return true;
}

#else

bool CoopContentMount_Mount()
{
	return false;
}

#endif // NO_STEAM
