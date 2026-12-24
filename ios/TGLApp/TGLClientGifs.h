/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* What TGLGifs needs from TGLClient. Client thread only. */
#import "TGLClient.h"
#include "tgl_gifs.h"

@interface TGLClient ()
- (tgl_gifs *)gifStore;                  /* NULL before the store exists */
- (void)queueUnsent:(int64_t)localID;    /* a pending message is sent when connected */
@end
