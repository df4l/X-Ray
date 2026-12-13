/*
 * DxErr.h (DirectX SDK June 2010) on top of MinGW-w64's dxerr9.h / libdxerr9.
 * Found before Sources/Externals/DXSDK_Jun2010/Include, whose copy needs the
 * MSVC SAL annotations.
 */
#ifndef XR_MINGW_DXERR_H
#define XR_MINGW_DXERR_H

#include <dxerr9.h>

#define DXGetErrorStringA      DXGetErrorString9A
#define DXGetErrorStringW      DXGetErrorString9W
#define DXGetErrorString       DXGetErrorString9
#define DXGetErrorDescriptionA DXGetErrorDescription9A
#define DXGetErrorDescriptionW DXGetErrorDescription9W
#define DXGetErrorDescription  DXGetErrorDescription9

#endif
