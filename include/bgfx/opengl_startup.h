/*
 * Copyright 2011-2026 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#ifndef BGFX_OPENGL_STARTUP_H_HEADER_GUARD
#define BGFX_OPENGL_STARTUP_H_HEADER_GUARD

#include <stdint.h>

#define BGFX_HAS_OPENGL_STARTUP_INFO 1
#define BGFX_OPENGL_STARTUP_API_UNKNOWN 0
#define BGFX_OPENGL_STARTUP_API_DESKTOP 1
#define BGFX_OPENGL_STARTUP_API_ES      2
#define BGFX_OPENGL_STARTUP_READY       1
#define BGFX_OPENGL_STARTUP_FAILED      2

/// A copy of the current OpenGL startup result. Version 1 has a fixed C layout.
typedef struct bgfx_opengl_startup_info_v1_s
{
    uint32_t attempt;
    uint32_t state;
    uint32_t api;
    uint32_t major;
    uint32_t minor;
    uint32_t profileMask;
    uint32_t nativeError;
    uint32_t hasDeviceUuid;
    uint8_t deviceUuid[16];
    char version[128];
    char vendor[128];
    char renderer[128];
    char stage[32];
    char operation[64];
} bgfx_opengl_startup_info_v1_t;

#endif // BGFX_OPENGL_STARTUP_H_HEADER_GUARD
