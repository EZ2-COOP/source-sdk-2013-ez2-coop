//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Mounts game content from other Steam apps by AppID, so gameinfo.txt
//			doesn't need install paths written into it.
//
//=============================================================================

#ifndef COOP_CONTENTMOUNT_H
#define COOP_CONTENTMOUNT_H
#ifdef _WIN32
#pragma once
#endif

// Rebuilds the GAME and MOD search paths from the "ClientFilesystem" block of gameinfo.txt.
// Returns false (leaving the search paths from gameinfo.txt's FileSystem block untouched)
// if the block is missing, Steam isn't available or a required app isn't installed.
bool CoopContentMount_Mount();

#endif // COOP_CONTENTMOUNT_H
