/* Public C ABI between Xenon and a game module for the runtime actions
 * service (the "Xenon Guide" menu's action registry). Pure C, header only.
 * A module that adopts it exports
 *
 *   void Xenon_AttachRuntimeActionsV1(const XenonRuntimeActionsV1* actions);
 *
 * Xenon calls it once after the module's compiled registry is bound (the
 * table is valid until the matching call with NULL, made before the module is
 * unloaded), and register_item() is accepted only during that attach call.
 * A module without the export loads unchanged. Structs only ever grow at the
 * end; every one carries struct_size. Strings cross as UTF-8 into
 * caller-owned buffers; nothing is allocated across the boundary.
 */
#ifndef XENON_RUNTIME_ACTIONS_API_H
#define XENON_RUNTIME_ACTIONS_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XENON_RUNTIME_ACTIONS_ABI 1

/* Result codes. */
#define XENON_ACTION_OK 0           /* done / queued */
#define XENON_ACTION_UNKNOWN 1      /* unknown id */
#define XENON_ACTION_UNAVAILABLE 2  /* known but not available now */
#define XENON_ACTION_BAD_ARGUMENT 3
#define XENON_ACTION_BUSY 4         /* queue full */
#define XENON_ACTION_BUFFER_TOO_SMALL 5 /* *needed is set */

/* Availability values of XenonActionStateV1::availability. */
#define XENON_AVAILABLE 0
#define XENON_UNAVAILABLE 1
#define XENON_HIDDEN 2

/* Kinds of XenonMenuItemV1::kind. */
#define XENON_KIND_COMMAND 0
#define XENON_KIND_TOGGLE 1
#define XENON_KIND_RANGE 2
#define XENON_KIND_CHOICE 3

typedef struct XenonActionStateV1 {
  uint32_t struct_size;
  uint8_t availability;
  uint8_t enabled;
  uint16_t reserved;
  int64_t value;
  int64_t min;
  int64_t max;
} XenonActionStateV1;

/* An item a module adds to the "game" page of the host overlay. Ids are
 * ASCII [a-z0-9._-]{1,63} and must not start with "xenon.". query and invoke
 * run on the runtime host thread: they must return quickly and never call
 * guest code or block on guest state (flip an atomic the hooks read). */
typedef struct XenonMenuItemV1 {
  uint32_t struct_size;
  const char* id;
  const char* label_key;
  const char* fallback_label_utf8;
  uint8_t kind;
  int32_t order;
  void* user;
  int32_t (*query)(void* user, XenonActionStateV1* out);
  int32_t (*invoke)(void* user, int64_t arg);
} XenonMenuItemV1;

typedef struct XenonRuntimeActionsV1 {
  uint32_t abi_version; /* XENON_RUNTIME_ACTIONS_ABI */
  uint32_t struct_size;
  void* context;
  /* Any thread, never blocks, never runs the action on the calling thread:
   * it is queued and run by the runtime host. */
  int32_t (*invoke)(void* ctx, const char* action_id, int64_t arg);
  int32_t (*query)(void* ctx, const char* action_id, XenonActionStateV1* out);
  int32_t (*get_string)(void* ctx, const char* key, char* buffer, uint32_t capacity,
                        uint32_t* needed);
  uint32_t (*title_language)(void* ctx); /* XAM language id */
  int32_t (*open_overlay)(void* ctx, const char* page); /* queues */
  int32_t (*register_item)(void* ctx, const XenonMenuItemV1* item); /* attach time only */
  /* Guest memory Xenon owns, released at session shutdown, for strings or
   * records the game's own UI must read. */
  int32_t (*alloc_guest)(void* ctx, uint32_t size, uint32_t alignment,
                         uint32_t* out_guest_address);
} XenonRuntimeActionsV1;

#ifdef __cplusplus
}
#endif

#endif /* XENON_RUNTIME_ACTIONS_API_H */
