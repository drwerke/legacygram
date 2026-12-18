/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Dynamic TL parser: loads a textual scheme.tl at run time and decodes/encodes values
 * without generated code for each layer (model: mtproto2json). A parsed schema is immutable, so it may be shared by threads; values are owned by the caller. */
#ifndef TGL_SCHEMA_H
#define TGL_SCHEMA_H
#include "tgl_tl.h"

typedef struct tgl_schema tgl_schema;
/* Supports: // and block comments, ---types---/---functions---, "// LAYER N", flags:# fields (also flags2:#),
 * flags.N?T conditionals, true, Vector<T>, vector<T> (bare), %T and lower-case bare types, !X, {X:Type} (ignored), explicit #id.
 * The CRC32 is computed when #id is missing. On error returns NULL and writes line/reason into err. */
tgl_schema *tgl_schema_parse(const char *text, size_t n, char *err, size_t errn);
void tgl_schema_free(tgl_schema *s);
int tgl_schema_layer(const tgl_schema *s);   /* 0 if absent */

typedef enum { TGL_V_INT, TGL_V_LONG, TGL_V_DOUBLE, TGL_V_BYTES /* string, bytes, int128, int256 */,
               TGL_V_BOOL, TGL_V_VECTOR, TGL_V_OBJECT } tgl_vkind;
typedef struct tgl_value {
    tgl_vkind kind;
    const char *name;                 /* constructor name (OBJECT), owned by the schema */
    uint32_t id;
    int64_t i;                        /* INT (signed), LONG, BOOL */
    double d;
    uint8_t *bytes; size_t nbytes;    /* BYTES: a copy, with an extra uncounted '\0' at the end */
    const char **keys;                /* OBJECT: field names, parallel to items */
    struct tgl_value **items; size_t count;   /* NULL = optional field absent */
} tgl_value;
/* Decodes a boxed object. Mandatory limits: depth 64, vectors no larger than the remaining bytes / minimum element size.
 * gzip_packed (0x3072cfa1) is expanded transparently. A top-level boxed Vector (0x1cb5c415) requires
 * result_type = "Vector<...>"; otherwise result_type may be NULL. */
int tgl_schema_decode(const tgl_schema *s, tgl_rbuf *r, const char *result_type, tgl_value **out);
void tgl_value_free(tgl_value *v);
const tgl_value *tgl_get(const tgl_value *obj, const char *path);  /* "a.b.0.c"; NULL if absent */
/* Return type of a method, e.g. "messages.Dialogs" or "Vector<User>"; NULL if unknown. */
const char *tgl_schema_result_type(const tgl_schema *s, const char *method);

/* Value construction (ownership of the children passes to the container). */
tgl_value *tgl_v_int(int64_t v);                       /* for int, long and # */
tgl_value *tgl_v_bool(int v);                          /* Bool e true */
tgl_value *tgl_v_double(double v);
tgl_value *tgl_v_bytes(const void *p, size_t n);
tgl_value *tgl_v_str(const char *s);
tgl_value *tgl_v_vector(void);
int tgl_v_push(tgl_value *vec, tgl_value *item);
tgl_value *tgl_v_object(const tgl_schema *s, const char *name);   /* constructor or method */
int tgl_v_set(tgl_value *obj, const char *key, tgl_value *v);     /* unknown field -> TGL_ERR_ARG, v is freed */
/* Serialises; the flags are computed from the fields present. A missing mandatory field -> TGL_ERR_ARG. */
int tgl_schema_encode(const tgl_schema *s, const tgl_value *v, tgl_wbuf *w);
#endif
