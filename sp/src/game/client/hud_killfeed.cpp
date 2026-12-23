//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose: Draws the killfeed. Players, allies and enemies are shown by name, with
//			the weapon that killed them between the names.
//
// $NoKeywords: $
//=============================================================================//
#include "cbase.h"
#include "hud_macros.h"
#include "hudelement.h"
#include "c_playerresource.h"
#include "iclientmode.h"
#include "hl2_shareddefs.h"
#include "filesystem.h"
#include "weapon_parse.h"
#include <vgui_controls/Controls.h>
#include <vgui_controls/Panel.h>
#include <vgui/ISurface.h>
#include <vgui/IScheme.h>
#include <vgui/ILocalize.h>

// memdbgon must be the last include file in a .cpp file!!!
#include "tier0/memdbgon.h"

static ConVar hud_deathnotice_time( "hud_deathnotice_time", "6", 0 );
static ConVar hud_killfeed_color_friendly( "hud_killfeed_color_friendly", "153 204 255", FCVAR_ARCHIVE, "Killfeed colour for NPCs that are friendly to the players (R G B, 0-255)" );
static ConVar hud_killfeed_color_enemy( "hud_killfeed_color_enemy", "255 64 64", FCVAR_ARCHIVE, "Killfeed colour for NPCs that are enemies of the players (R G B, 0-255)" );
static ConVar hud_killfeed_color_neutral( "hud_killfeed_color_neutral", "255 255 255", FCVAR_ARCHIVE, "Killfeed colour for neutral NPCs (R G B, 0-255)" );

// Which glyph in which font file is the icon of each weapon. See the file for how to add more.
#define KILLFEED_ICON_FILE			"scripts/killfeed_icons.txt"
#define KILLFEED_DEFAULT_ICON		"_default"
#define KILLFEED_ICON_FONT_FLAGS	( vgui::ISurface::FONTFLAG_ANTIALIAS | vgui::ISurface::FONTFLAG_ADDITIVE )

// Icon fonts are made this tall at 640x480 unless the file says otherwise
#define KILLFEED_ICON_DEFAULT_TALL		32.0f

// How far down its em square the middle of an icon's ink is, unless the file says otherwise
#define KILLFEED_ICON_DEFAULT_CENTER	0.3f

// Weapon selection icons sit on the baseline of their font
#define KILLFEED_SCRIPT_ICON_CENTER		0.6f

// How far down the names' font the middle of their text is
#define KILLFEED_LINE_CENTER			0.6f

//-----------------------------------------------------------------------------
// Purpose: A glyph is written as the character itself, or as a hex number (0xE000)
//-----------------------------------------------------------------------------
static wchar_t ParseKillFeedGlyph( const char *pszGlyph )
{
	if ( !pszGlyph[0] )
		return 0;

	if ( pszGlyph[0] == '0' && ( pszGlyph[1] == 'x' || pszGlyph[1] == 'X' ) )
		return (wchar_t)strtol( pszGlyph + 2, NULL, 16 );

	wchar_t wszGlyph[2];
	g_pVGuiLocalize->ConvertANSIToUnicode( pszGlyph, wszGlyph, sizeof( wszGlyph ) );
	return wszGlyph[0];
}

//-----------------------------------------------------------------------------
// Purpose: Reads a number out of a TrueType file's big endian data
//-----------------------------------------------------------------------------
static unsigned int ReadBigEndian16( const unsigned char *p )
{
	return ( (unsigned int)p[0] << 8 ) | p[1];
}

static unsigned int ReadBigEndian32( const unsigned char *p )
{
	return ( (unsigned int)p[0] << 24 ) | ( (unsigned int)p[1] << 16 ) | ( (unsigned int)p[2] << 8 ) | p[3];
}

//-----------------------------------------------------------------------------
// Purpose: Reads the family name out of a TrueType font file. A font made from
//			the file has to be asked for by that name.
//-----------------------------------------------------------------------------
static bool GetFontFileFamilyName( const char *pszFile, char *pszName, int nMaxLen )
{
	CUtlBuffer buf;
	if ( !g_pFullFileSystem->ReadFile( pszFile, "GAME", buf ) )
		return false;

	const unsigned char *pData = (const unsigned char *)buf.Base();
	unsigned int nSize = buf.TellPut();
	if ( nSize < 12 )
		return false;

	bool bFound = false;
	unsigned int nTables = ReadBigEndian16( pData + 4 );
	for ( unsigned int i = 0; i < nTables; i++ )
	{
		unsigned int nRecord = 12 + i * 16;
		if ( nRecord + 16 > nSize )
			break;

		if ( Q_strncmp( (const char *)pData + nRecord, "name", 4 ) != 0 )
			continue;

		unsigned int nTable = ReadBigEndian32( pData + nRecord + 8 );
		if ( nTable + 6 > nSize )
			break;

		unsigned int nNames = ReadBigEndian16( pData + nTable + 2 );
		unsigned int nStrings = nTable + ReadBigEndian16( pData + nTable + 4 );
		for ( unsigned int j = 0; j < nNames; j++ )
		{
			unsigned int nName = nTable + 6 + j * 12;
			if ( nName + 12 > nSize )
				break;

			// Name ID 1 is the font family
			if ( ReadBigEndian16( pData + nName + 6 ) != 1 )
				continue;

			unsigned int nPlatform = ReadBigEndian16( pData + nName );
			unsigned int nLength = ReadBigEndian16( pData + nName + 8 );
			unsigned int nOffset = nStrings + ReadBigEndian16( pData + nName + 10 );
			if ( nOffset + nLength > nSize )
				continue;

			// Windows names are UTF-16, Macintosh names are single byte. Prefer the Windows one.
			if ( nPlatform == 3 )
			{
				int nChars = MIN( (int)( nLength / 2 ), nMaxLen - 1 );
				for ( int k = 0; k < nChars; k++ )
				{
					pszName[k] = pData[nOffset + k * 2] == 0 ? pData[nOffset + k * 2 + 1] : '?';
				}
				pszName[nChars] = '\0';
				return nChars > 0;
			}
			else if ( nPlatform == 1 && !bFound )
			{
				int nChars = MIN( (int)nLength, nMaxLen - 1 );
				Q_memcpy( pszName, pData + nOffset, nChars );
				pszName[nChars] = '\0';
				bFound = nChars > 0;
			}
		}
	}

	return bFound;
}

//-----------------------------------------------------------------------------
// Purpose: Makes or resizes a font from a font file in the game's resource folder
//-----------------------------------------------------------------------------
static bool SetFontFromFile( vgui::HFont &hFont, const char *pszFile, int nTall, int nWeight, int nFlags )
{
	char szFamily[128];
	if ( !GetFontFileFamilyName( pszFile, szFamily, sizeof( szFamily ) ) )
		return false;

	vgui::surface()->AddCustomFontFile( NULL, pszFile );

	if ( hFont == vgui::INVALID_FONT )
	{
		hFont = vgui::surface()->CreateFont();
	}

	return vgui::surface()->SetFontGlyphSet( hFont, szFamily, nTall, nWeight, 0, 0, nFlags );
}

static Color ReadKillFeedColor( ConVar &var )
{
	int r = 255, g = 255, b = 255;
	sscanf( var.GetString(), "%d %d %d", &r, &g, &b );
	return Color( clamp( r, 0, 255 ), clamp( g, 0, 255 ), clamp( b, 0, 255 ), 255 );
}

// A player or NPC in a death notice
struct KillFeedEntity_t
{
	char		szName[64];
	int			iEntIndex;
	int			iSide;
};

// Contents of each entry in our list of death notices
struct KillFeedItem_t
{
	KillFeedEntity_t	Killer;
	KillFeedEntity_t	Victim;
	int					iIconSet;
	wchar_t				wGlyph;
	bool				bSuicide;
	float				flDisplayTime;
};

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
class CHudKillFeed : public CHudElement, public vgui::Panel
{
	DECLARE_CLASS_SIMPLE( CHudKillFeed, vgui::Panel );
public:
	CHudKillFeed( const char *pElementName );

	void Init( void );
	void VidInit( void );
	virtual bool ShouldDraw( void );
	virtual void Paint( void );
	virtual void ApplySchemeSettings( vgui::IScheme *scheme );
	virtual void ApplySettings( KeyValues *inResourceData );

	void MsgFunc_KillFeed( bf_read &msg );

private:
	// A font that icons are drawn with, and where the middle of the icons in it is
	struct IconSet_t
	{
		char			szFile[128];		// Font file. Empty for a font made from the icon in a weapon script
		char			szFamily[64];		// Family of the font a weapon script's icon comes from
		float			flTall;				// Size at 640x480, for font files
		float			flInkCenter;		// How far down the em square the middle of the ink is
		int				nTall;				// Size on screen
		vgui::HFont		hFont;
		bool			bValid;
	};

	struct IconEntry_t
	{
		char			szWeapon[64];
		int				iIconSet;
		wchar_t			wGlyph;
	};

	void UpdateFonts( void );
	void LoadIcons( void );
	vgui::HFont GetNameFont( void );
	int FindScriptIconSet( const char *pszFamily );
	bool FindIcon( const char *pszWeapon, int &iIconSet, wchar_t &wGlyph );
	Color GetEntityColor( const KillFeedEntity_t &entity );
	void RetireExpiredNotices( void );

	CPanelAnimationVarAliasType( float, m_flLineHeight, "LineHeight", "22", "proportional_float" );
	CPanelAnimationVarAliasType( float, m_flYStart, "YStart", "10", "proportional_float" );
	CPanelAnimationVarAliasType( float, m_flGap, "Gap", "5", "proportional_float" );
	CPanelAnimationVarAliasType( float, m_flNameFontTall, "NameFontTall", "16", "proportional_float" );
	CPanelAnimationVarAliasType( float, m_flWeaponIconTall, "WeaponIconTall", "28", "proportional_float" );

	CPanelAnimationVar( float, m_flMaxDeathNotices, "MaxDeathNotices", "6" );

	CPanelAnimationVar( bool, m_bRightJustify, "RightJustify", "1" );

	CPanelAnimationVar( vgui::HFont, m_hTextFont, "TextFont", "Default" );

	CPanelAnimationStringVar( 128, m_szNameFontFile, "NameFontFile", "" );

	vgui::HFont		m_hNameFont;
	bool			m_bNameFontValid;
	bool			m_bIconsLoaded;

	CUtlVector<IconSet_t> m_IconSets;
	CUtlVector<IconEntry_t> m_Icons;

	CUtlVector<KillFeedItem_t> m_DeathNotices;
};

using namespace vgui;

DECLARE_HUDELEMENT( CHudKillFeed );
DECLARE_HUD_MESSAGE( CHudKillFeed, KillFeed );

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
CHudKillFeed::CHudKillFeed( const char *pElementName ) :
	CHudElement( pElementName ), BaseClass( NULL, "HudDeathNotice" )
{
	vgui::Panel *pParent = g_pClientMode->GetViewport();
	SetParent( pParent );

	m_hNameFont = vgui::INVALID_FONT;
	m_bNameFontValid = false;
	m_bIconsLoaded = false;

	SetHiddenBits( HIDEHUD_MISCSTATUS );

	SetSize( ScreenWidth(), ScreenHeight() );
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
void CHudKillFeed::ApplySchemeSettings( IScheme *scheme )
{
	BaseClass::ApplySchemeSettings( scheme );
	SetPaintBackgroundEnabled( false );

	SetSize( ScreenWidth(), ScreenHeight() );

	UpdateFonts();
}

//-----------------------------------------------------------------------------
// Purpose: The layout decides which font file the names are drawn with
//-----------------------------------------------------------------------------
void CHudKillFeed::ApplySettings( KeyValues *inResourceData )
{
	BaseClass::ApplySettings( inResourceData );

	UpdateFonts();
}

//-----------------------------------------------------------------------------
// Purpose: The names come from the font file in the layout, without one they use the
//			layout's TextFont. The icon fonts come from the icon file.
//-----------------------------------------------------------------------------
void CHudKillFeed::UpdateFonts( void )
{
	if ( m_szNameFontFile[0] )
	{
		m_bNameFontValid = SetFontFromFile( m_hNameFont, m_szNameFontFile, (int)m_flNameFontTall, 500, vgui::ISurface::FONTFLAG_ANTIALIAS );
	}

	LoadIcons();

	for ( int i = 0; i < m_IconSets.Count(); i++ )
	{
		IconSet_t &set = m_IconSets[i];

		if ( set.szFile[0] )
		{
			set.nTall = vgui::scheme()->GetProportionalScaledValue( (int)set.flTall );
			set.bValid = SetFontFromFile( set.hFont, set.szFile, set.nTall, 0, KILLFEED_ICON_FONT_FLAGS );
		}
		else
		{
			set.nTall = (int)m_flWeaponIconTall;
			set.bValid = surface()->SetFontGlyphSet( set.hFont, set.szFamily, set.nTall, 0, 0, 0, KILLFEED_ICON_FONT_FLAGS );
		}
	}
}

//-----------------------------------------------------------------------------
// Purpose: Reads which glyph of which font file is the icon of each weapon. A font
//			listed later in the file replaces the icons of the fonts before it.
//-----------------------------------------------------------------------------
void CHudKillFeed::LoadIcons( void )
{
	if ( m_bIconsLoaded )
		return;

	m_bIconsLoaded = true;

	KeyValues *pKV = new KeyValues( "KillFeedIcons" );
	if ( !pKV->LoadFromFile( g_pFullFileSystem, KILLFEED_ICON_FILE, "GAME" ) )
	{
		Warning( "Killfeed: couldn't load %s\n", KILLFEED_ICON_FILE );
		pKV->deleteThis();
		return;
	}

	for ( KeyValues *pFont = pKV->GetFirstTrueSubKey(); pFont; pFont = pFont->GetNextTrueSubKey() )
	{
		IconSet_t set;
		Q_strncpy( set.szFile, pFont->GetName(), sizeof( set.szFile ) );
		set.szFamily[0] = '\0';
		set.flTall = pFont->GetFloat( "tall", KILLFEED_ICON_DEFAULT_TALL );
		set.flInkCenter = pFont->GetFloat( "ycenter", KILLFEED_ICON_DEFAULT_CENTER );
		set.nTall = 0;
		set.hFont = vgui::INVALID_FONT;
		set.bValid = false;
		int iIconSet = m_IconSets.AddToTail( set );

		for ( KeyValues *pKey = pFont->GetFirstValue(); pKey; pKey = pKey->GetNextValue() )
		{
			const char *pszWeapon = pKey->GetName();
			if ( FStrEq( pszWeapon, "tall" ) || FStrEq( pszWeapon, "ycenter" ) )
				continue;

			wchar_t wGlyph = ParseKillFeedGlyph( pKey->GetString() );
			if ( !wGlyph )
				continue;

			IconEntry_t *pEntry = NULL;
			for ( int i = 0; i < m_Icons.Count(); i++ )
			{
				if ( !Q_stricmp( m_Icons[i].szWeapon, pszWeapon ) )
				{
					pEntry = &m_Icons[i];
					break;
				}
			}

			if ( !pEntry )
			{
				pEntry = &m_Icons[ m_Icons.AddToTail() ];
				Q_strncpy( pEntry->szWeapon, pszWeapon, sizeof( pEntry->szWeapon ) );
			}

			pEntry->iIconSet = iIconSet;
			pEntry->wGlyph = wGlyph;
		}
	}

	pKV->deleteThis();
}

//-----------------------------------------------------------------------------
// Purpose: Weapons that are not in the icon file are drawn with the icon from their
//			weapon script, in a font made from the family that icon comes from
//-----------------------------------------------------------------------------
int CHudKillFeed::FindScriptIconSet( const char *pszFamily )
{
	for ( int i = 0; i < m_IconSets.Count(); i++ )
	{
		if ( !m_IconSets[i].szFile[0] && FStrEq( m_IconSets[i].szFamily, pszFamily ) )
			return i;
	}

	IconSet_t set;
	set.szFile[0] = '\0';
	Q_strncpy( set.szFamily, pszFamily, sizeof( set.szFamily ) );
	set.flTall = 0.0f;
	set.flInkCenter = KILLFEED_SCRIPT_ICON_CENTER;
	set.nTall = (int)m_flWeaponIconTall;
	set.hFont = surface()->CreateFont();
	set.bValid = surface()->SetFontGlyphSet( set.hFont, set.szFamily, set.nTall, 0, 0, 0, KILLFEED_ICON_FONT_FLAGS );

	return m_IconSets.AddToTail( set );
}

//-----------------------------------------------------------------------------
// Purpose: Finds the weapon in the icon file. The outputs are only set if it is there.
//-----------------------------------------------------------------------------
bool CHudKillFeed::FindIcon( const char *pszWeapon, int &iIconSet, wchar_t &wGlyph )
{
	for ( int i = 0; i < m_Icons.Count(); i++ )
	{
		if ( !Q_stricmp( m_Icons[i].szWeapon, pszWeapon ) )
		{
			iIconSet = m_Icons[i].iIconSet;
			wGlyph = m_Icons[i].wGlyph;
			return true;
		}
	}

	return false;
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
vgui::HFont CHudKillFeed::GetNameFont( void )
{
	return m_bNameFontValid ? m_hNameFont : m_hTextFont;
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
void CHudKillFeed::Init( void )
{
	HOOK_HUD_MESSAGE( CHudKillFeed, KillFeed );
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
void CHudKillFeed::VidInit( void )
{
	m_DeathNotices.Purge();
}

//-----------------------------------------------------------------------------
// Purpose: Draw if we've got at least one death notice in the queue
//-----------------------------------------------------------------------------
bool CHudKillFeed::ShouldDraw( void )
{
	return ( CHudElement::ShouldDraw() && ( m_DeathNotices.Count() ) );
}

//-----------------------------------------------------------------------------
// Purpose: Players have the colour they picked, NPCs have the colour of their side
//-----------------------------------------------------------------------------
Color CHudKillFeed::GetEntityColor( const KillFeedEntity_t &entity )
{
	switch ( entity.iSide )
	{
	case DEATHNOTICE_SIDE_FRIENDLY:
		return ReadKillFeedColor( hud_killfeed_color_friendly );

	case DEATHNOTICE_SIDE_ENEMY:
		return ReadKillFeedColor( hud_killfeed_color_enemy );

	case DEATHNOTICE_SIDE_NEUTRAL:
		return ReadKillFeedColor( hud_killfeed_color_neutral );
	}

	return g_PR ? g_PR->GetNameColor( entity.iEntIndex ) : COLOR_YELLOW;
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
void CHudKillFeed::Paint()
{
	enum
	{
		SEGMENT_NAME,
		SEGMENT_GLYPH,
		SEGMENT_TEXT,
	};

	struct Segment_t
	{
		int				iType;
		int				nWide;
		int				nXOffset;
		int				nYOffset;
		vgui::HFont		hFont;
		wchar_t			wszText[64];
		Color			color;
	};

	vgui::HFont hNameFont = GetNameFont();
	Color iconColor( 255, 80, 0, 255 );

	// Icons are lined up with the middle of the names' text
	int nLineCenter = (int)( KILLFEED_LINE_CENTER * (float)surface()->GetFontTall( hNameFont ) );

	// Looks bad all crunched up in the corner
	int nPadding = vgui::scheme()->GetProportionalScaledValue( 16 );
	int nGap = (int)m_flGap;

	int iCount = m_DeathNotices.Count();
	for ( int i = 0; i < iCount; i++ )
	{
		const KillFeedItem_t &notice = m_DeathNotices[i];

		Segment_t segments[3];
		int nSegments = 0;

		Segment_t killer;
		killer.iType = SEGMENT_NAME;
		killer.nXOffset = 0;
		killer.nYOffset = 0;
		killer.hFont = hNameFont;
		killer.color = GetEntityColor( notice.Killer );
		g_pVGuiLocalize->ConvertANSIToUnicode( notice.Killer.szName, killer.wszText, sizeof( killer.wszText ) );

		Segment_t victim;
		victim.iType = SEGMENT_NAME;
		victim.nXOffset = 0;
		victim.nYOffset = 0;
		victim.hFont = hNameFont;
		victim.color = GetEntityColor( notice.Victim );
		g_pVGuiLocalize->ConvertANSIToUnicode( notice.Victim.szName, victim.wszText, sizeof( victim.wszText ) );

		Segment_t icon;
		icon.nXOffset = 0;
		icon.nYOffset = 0;
		icon.color = iconColor;

		const IconSet_t *pIconSet = ( notice.wGlyph && m_IconSets.IsValidIndex( notice.iIconSet ) ) ? &m_IconSets[notice.iIconSet] : NULL;
		if ( pIconSet && pIconSet->bValid )
		{
			icon.iType = SEGMENT_GLYPH;
			icon.hFont = pIconSet->hFont;
			icon.wszText[0] = notice.wGlyph;
			icon.wszText[1] = L'\0';

			// The middle of the ink is in a different place in each font
			icon.nYOffset = nLineCenter - (int)( pIconSet->flInkCenter * (float)pIconSet->nTall );
		}
		else
		{
			// No icon, so say it in the same font as the names
			icon.iType = SEGMENT_TEXT;
			icon.hFont = hNameFont;
			Q_wcsncpy( icon.wszText, notice.bSuicide ? L"died" : L"killed", sizeof( icon.wszText ) );
		}

		// The glyphs go before the victim, a plain "died" goes after him
		if ( notice.bSuicide )
		{
			if ( icon.iType == SEGMENT_TEXT )
			{
				segments[nSegments++] = victim;
				segments[nSegments++] = icon;
			}
			else
			{
				segments[nSegments++] = icon;
				segments[nSegments++] = victim;
			}
		}
		else
		{
			segments[nSegments++] = killer;
			segments[nSegments++] = icon;
			segments[nSegments++] = victim;
		}

		int nTotalWide = nGap * ( nSegments - 1 );
		for ( int j = 0; j < nSegments; j++ )
		{
			Segment_t &segment = segments[j];

			int nTall;
			switch ( segment.iType )
			{
			case SEGMENT_GLYPH:
			{
				// Icons are spaced by their ink, which can stick out past the width the font gives the character
				int a, b, c;
				surface()->GetCharABCwide( segment.hFont, segment.wszText[0], a, b, c );
				if ( b > 0 )
				{
					segment.nXOffset = -a;
					segment.nWide = b;
				}
				else
				{
					segment.nXOffset = 0;
					segment.nWide = surface()->GetCharacterWidth( segment.hFont, segment.wszText[0] );
				}
				break;
			}

			default:
				surface()->GetTextSize( segment.hFont, segment.wszText, segment.nWide, nTall );
				break;
			}

			nTotalWide += segment.nWide;
		}

		int x = m_bRightJustify ? ( GetWide() - nTotalWide - nPadding ) : nPadding;
		int y = (int)m_flYStart + (int)( m_flLineHeight * i );

		for ( int j = 0; j < nSegments; j++ )
		{
			const Segment_t &segment = segments[j];

			surface()->DrawSetTextFont( segment.hFont );
			surface()->DrawSetTextColor( segment.color );
			surface()->DrawSetTextPos( x + segment.nXOffset, y + segment.nYOffset );
			surface()->DrawUnicodeString( segment.wszText );

			x += segment.nWide + nGap;
		}
	}

	// Now retire any death notices that have expired
	RetireExpiredNotices();
}

//-----------------------------------------------------------------------------
// Purpose:
//-----------------------------------------------------------------------------
void CHudKillFeed::RetireExpiredNotices( void )
{
	// Loop backwards because we might remove one
	int iSize = m_DeathNotices.Size();
	for ( int i = iSize-1; i >= 0; i-- )
	{
		if ( m_DeathNotices[i].flDisplayTime < gpGlobals->curtime )
		{
			m_DeathNotices.Remove(i);
		}
	}
}

//-----------------------------------------------------------------------------
// Purpose: Server's told us that someone's died
//-----------------------------------------------------------------------------
void CHudKillFeed::MsgFunc_KillFeed( bf_read &msg )
{
	KillFeedItem_t notice;
	char szWeapon[64];

	notice.Victim.iEntIndex = msg.ReadShort();
	notice.Killer.iEntIndex = msg.ReadShort();
	msg.ReadString( notice.Victim.szName, sizeof( notice.Victim.szName ) );
	msg.ReadString( notice.Killer.szName, sizeof( notice.Killer.szName ) );
	notice.Victim.iSide = msg.ReadByte();
	notice.Killer.iSide = msg.ReadByte();
	msg.ReadString( szWeapon, sizeof( szWeapon ) );

	if ( hud_deathnotice_time.GetFloat() == 0 )
		return;

	// Do we have too many death messages in the queue?
	if ( m_DeathNotices.Count() > 0 &&
		m_DeathNotices.Count() >= (int)m_flMaxDeathNotices )
	{
		// Remove the oldest one in the queue, which will always be the first
		m_DeathNotices.Remove(0);
	}

	notice.flDisplayTime = gpGlobals->curtime + hud_deathnotice_time.GetFloat();
	notice.bSuicide = ( !notice.Killer.iEntIndex || notice.Killer.iEntIndex == notice.Victim.iEntIndex );

	// Try and find the weapon in the icon file, otherwise use the icon from its weapon script,
	// otherwise use the default icon. A suicide always gets the default icon.
	notice.iIconSet = -1;
	notice.wGlyph = 0;

	if ( !m_bIconsLoaded )
	{
		UpdateFonts();
	}

	if ( !notice.bSuicide && !FindIcon( szWeapon, notice.iIconSet, notice.wGlyph ) )
	{
		WEAPON_FILE_INFO_HANDLE hWeaponInfo = LookupWeaponInfoSlot( VarArgs( "weapon_%s", szWeapon ) );
		FileWeaponInfo_t *pWeaponInfo = hWeaponInfo != GetInvalidWeaponInfoHandle() ? GetFileWeaponInfoFromHandle( hWeaponInfo ) : NULL;
		CHudTexture *pIcon = pWeaponInfo ? pWeaponInfo->iconInactive : NULL;
		if ( pIcon && pIcon->bRenderUsingFont && pIcon->hFont != vgui::INVALID_FONT && pIcon->cCharacterInFont )
		{
			notice.iIconSet = FindScriptIconSet( surface()->GetFontName( pIcon->hFont ) );
			notice.wGlyph = (unsigned char)pIcon->cCharacterInFont;
		}
	}

	if ( !notice.wGlyph )
	{
		FindIcon( KILLFEED_DEFAULT_ICON, notice.iIconSet, notice.wGlyph );
	}

	m_DeathNotices.AddToTail( notice );

	char sDeathMsg[512];

	// Record the death notice in the console
	if ( notice.bSuicide )
	{
		if ( FStrEq( szWeapon, "worldspawn" ) )
		{
			Q_snprintf( sDeathMsg, sizeof( sDeathMsg ), "%s died.\n", notice.Victim.szName );
		}
		else
		{
			Q_snprintf( sDeathMsg, sizeof( sDeathMsg ), "%s suicided.\n", notice.Victim.szName );
		}
	}
	else
	{
		Q_snprintf( sDeathMsg, sizeof( sDeathMsg ), "%s killed %s", notice.Killer.szName, notice.Victim.szName );

		if ( szWeapon[0] && !FStrEq( szWeapon, "world" ) )
		{
			Q_strncat( sDeathMsg, VarArgs( " with %s.\n", szWeapon ), sizeof( sDeathMsg ), COPY_ALL_CHARACTERS );
		}
		else
		{
			Q_strncat( sDeathMsg, ".\n", sizeof( sDeathMsg ), COPY_ALL_CHARACTERS );
		}
	}

	Msg( "%s", sDeathMsg );
}
