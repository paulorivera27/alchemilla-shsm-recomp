// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef ALCHEMILLA_IOS_INFO_H
#define ALCHEMILLA_IOS_INFO_H

#include "core/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IosInfo {
    u32 number;
    u32 version;
    u32 date;
    u32 mem2_end;
} IosInfo;

/** Returns the values the given IOS version leaves in low memory, or NULL for an unknown number. */
const IosInfo* ios_info_find(u32 number);

#ifdef __cplusplus
}
#endif

#endif
