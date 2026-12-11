/* Test-only stand-in for mscms.dll: Wine 9 lacks WcsCreateIccProfile which Qt's Windows platform
   plugin imports. All functions report failure so Qt falls back to the default color space. */
#include <windows.h>
__declspec(dllexport) BOOL WINAPI CloseColorProfile(HANDLE profile) { (void)profile; return TRUE; }
__declspec(dllexport) BOOL WINAPI GetColorProfileFromHandle(HANDLE profile, PBYTE buffer, PDWORD size) { (void)profile; (void)buffer; if (size) *size = 0; return FALSE; }
__declspec(dllexport) HANDLE WINAPI OpenColorProfileW(void* profile, DWORD access, DWORD share, DWORD creation) { (void)profile; (void)access; (void)share; (void)creation; return NULL; }
__declspec(dllexport) HANDLE WINAPI WcsCreateIccProfile(HANDLE profile, DWORD options) { (void)profile; (void)options; return NULL; }
