/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* OPTIONAL, for your own builds only. Without this file the app still builds and asks for api_id and api_hash at first launch
 * ("API keys" screen, stored in the Keychain). Copy this file to TGLSecrets.h (git-ignored) only if you want to embed YOUR values
 * (https://my.telegram.org -> "API development tools") in `make ipa`.
 * `make release` NEVER includes it (-DTGL_NO_EMBEDDED_KEYS): the release package is neutral.
 * Never commit TGLSecrets.h, a package built with it, or an api_id/api_hash in any other file. */
#ifndef TGL_SECRETS_H
#define TGL_SECRETS_H

#define TGL_API_ID   0                       /* integer, e.g. 123456 */
#define TGL_API_HASH "00000000000000000000000000000000"   /* 32 hexadecimal characters (needed from login onwards) */

/* The server (public or test) is chosen at run time inside the app: nothing to set here. */

#endif
