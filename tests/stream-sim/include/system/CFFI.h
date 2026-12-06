#ifndef LIME_TEST_SYSTEM_CFFI_H
#define LIME_TEST_SYSTEM_CFFI_H

// Minimal stand-in for hxcpp's <system/CFFI.h> so the streaming audio sources
// can be compiled into this standalone harness. None of the CFFI entry points
// are exercised here: the driver talks to lime::StreamSource directly, which
// is where all of the streaming behaviour lives.

#include <stddef.h>
#include <stdint.h>

typedef void* value;

static inline int val_id (const char*) { return 0; }
static inline value alloc_int (int) { return 0; }
static inline value alloc_float (float) { return 0; }
static inline value alloc_null () { return 0; }
static inline void alloc_field (value, int, value) {}
static inline int val_int (value) { return 0; }
static inline value val_field (value, int) { return 0; }
static inline int val_is_null (value v) { return v == 0; }
static inline int val_is_string (value) { return 0; }
static inline const char* val_string (value v) { return (const char*)v; }
static inline value val_to_buffer (value) { return 0; }
static inline unsigned char* buffer_data (value) { return 0; }
static inline value* alloc_root () { static value root = 0; return &root; }
static inline void free_root (value*) {}

#define DEFINE_PRIME1(name)
#define DEFINE_PRIME1v(name)
#define DEFINE_PRIME2(name)
#define DEFINE_PRIME2v(name)
#define DEFINE_PRIME4v(name)

#endif
