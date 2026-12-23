/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_model: the name people know a device by, from its hardware name ("iPhone2,1" -> "iPhone 3GS"). It is what the list of active
 * sessions of the account shows. */
#ifndef TGL_MODEL_H
#define TGL_MODEL_H

/* NULL for a device that is not in the table. A static string. */
const char *tgl_model_name(const char *machine);

#endif
