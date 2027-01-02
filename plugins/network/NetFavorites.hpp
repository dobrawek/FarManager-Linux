#ifndef __NETFAVORITES_HPP__
#define __NETFAVORITES_HPP__

#include <windows.h>
#include "NetClass.hpp"

struct FAVORITEITEM
{
	const wchar_t* lpRemoteName;
#ifdef _WIN32 // Mounting and authentication are up to the system on other platforms
	const wchar_t* lpUserName;
	const wchar_t* lpPassword;
#endif
};

#define FAVORITES_UPBROWSE_TO_FAVORITES 0x01L
#define FAVORITES_CHECK_RESOURCES       0x02L

#define FAVORITES_DEFAULTS (FAVORITES_UPBROWSE_TO_FAVORITES|FAVORITES_CHECK_RESOURCES)

bool EnumFavorites(const NetResource* pNR, NetResourceList* pList);
bool CheckFavoriteItem(const NetResource* pNR);
bool InFavoriteExists(const wchar_t* lpRemoteName);
void WriteFavoriteItem(const FAVORITEITEM* lpFavItem);
#ifdef _WIN32
bool ReadFavoriteItem(FAVORITEITEM* lpFavItem);
#endif
bool GetFavoritesParent(const NetResource& SrcRes, NetResource* lpParent);
bool GetFavoriteResource(const wchar_t* SrcName, NetResource* DstNetResource);
bool RemoveFromFavorites(const wchar_t* SrcName);

#endif //__NETFAVORITES_HPP__
