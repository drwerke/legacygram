/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The hardware H.264 codec for calls (core/tgl_vhw.h). On iOS 6 VideoToolbox is not a public API: it is loaded at run time, never
 * linked, and ready() says whether sessions can really be made on this device. Without it calls keep using VP8 in software. */
#include "tgl_vhw.h"

const tgl_vhw *TGLVideoHWOps(void);
