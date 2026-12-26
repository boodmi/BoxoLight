// BoxoLight: declarations that the Windows SDK has but mingw-w64 lacks.
// Force-included for C++ sources of MinGW builds only (see app/app.pro).
#pragma once

#if defined(__cplusplus) && defined(__MINGW32__)

#include <windows.h>
#include <d3d11_4.h>

DEFINE_ENUM_FLAG_OPERATORS(D3D11_FENCE_FLAG)

static const GUID D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0 =
    { 0xb8be4ccb, 0xcf53, 0x46ba, { 0x8d, 0x59, 0xd6, 0xb8, 0xa6, 0xda, 0x5d, 0x2a } };
static const GUID D3D11_DECODER_PROFILE_AV1_VLD_PROFILE1 =
    { 0x6936ff0f, 0x45b1, 0x4163, { 0x9c, 0xc1, 0x64, 0x6e, 0xf6, 0x94, 0x61, 0x08 } };

// Only used through GetProcAddress(), so the declaration is all that's needed
extern "C" HRESULT WINAPI DXGIDisableVBlankVirtualization(void);

#endif
