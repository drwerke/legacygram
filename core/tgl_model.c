/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_model.c: see tgl_model.h */
#include "tgl_model.h"
#include <stddef.h>
#include <string.h>

/* Every device that can run iOS 6, then the later ones that still run 32-bit apps (up to iOS 10). */
static const struct { const char *machine, *name; } models[] = {
    { "iPhone2,1", "iPhone 3GS" },
    { "iPhone3,1", "iPhone 4" }, { "iPhone3,2", "iPhone 4" }, { "iPhone3,3", "iPhone 4" },
    { "iPhone4,1", "iPhone 4S" },
    { "iPhone5,1", "iPhone 5" }, { "iPhone5,2", "iPhone 5" },
    { "iPod4,1", "iPod touch 4" }, { "iPod5,1", "iPod touch 5" },
    { "iPad2,1", "iPad 2" }, { "iPad2,2", "iPad 2" }, { "iPad2,3", "iPad 2" }, { "iPad2,4", "iPad 2" },
    { "iPad2,5", "iPad mini" }, { "iPad2,6", "iPad mini" }, { "iPad2,7", "iPad mini" },
    { "iPad3,1", "iPad 3" }, { "iPad3,2", "iPad 3" }, { "iPad3,3", "iPad 3" },
    { "iPad3,4", "iPad 4" }, { "iPad3,5", "iPad 4" }, { "iPad3,6", "iPad 4" },
    { "iPhone5,3", "iPhone 5c" }, { "iPhone5,4", "iPhone 5c" },
    { "iPhone6,1", "iPhone 5s" }, { "iPhone6,2", "iPhone 5s" },
    { "iPhone7,2", "iPhone 6" }, { "iPhone7,1", "iPhone 6 Plus" },
    { "iPhone8,1", "iPhone 6s" }, { "iPhone8,2", "iPhone 6s Plus" }, { "iPhone8,4", "iPhone SE" },
    { "iPhone9,1", "iPhone 7" }, { "iPhone9,3", "iPhone 7" }, { "iPhone9,2", "iPhone 7 Plus" }, { "iPhone9,4", "iPhone 7 Plus" },
    { "iPod7,1", "iPod touch 6" },
    { "iPad4,1", "iPad Air" }, { "iPad4,2", "iPad Air" }, { "iPad4,3", "iPad Air" },
    { "iPad4,4", "iPad mini 2" }, { "iPad4,5", "iPad mini 2" }, { "iPad4,6", "iPad mini 2" },
    { "iPad4,7", "iPad mini 3" }, { "iPad4,8", "iPad mini 3" }, { "iPad4,9", "iPad mini 3" },
    { "iPad5,1", "iPad mini 4" }, { "iPad5,2", "iPad mini 4" },
    { "iPad5,3", "iPad Air 2" }, { "iPad5,4", "iPad Air 2" },
};

const char *tgl_model_name(const char *machine)
{
    size_t i;
    for (i = 0; machine && i < sizeof models / sizeof models[0]; i++)
        if (strcmp(models[i].machine, machine) == 0)
            return models[i].name;
    return NULL;
}
