/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* AVAssetWriter as tgl_vwriter's platform part. The file holds our own camera picture: it lives in a directory of its own in the
 * app's tmp, has its name removed as soon as it is opened, and whatever a crash left there is deleted at launch. */
#include "tgl_vwriter.h"

const tgl_wr_io *TGLVideoWriterIO(void);     /* the first use deletes leftovers */
