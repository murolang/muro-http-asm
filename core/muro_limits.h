/* Source of truth for the HTTP limits read by scripts/stage-books.sh (used
   by both scripts/emit.sh and scripts/emit-c-ref.sh). scripts/emit.sh only
   rewrites this header when HEADER_LIMIT or BODY_LIMIT overrides are set.
   MURO_WS_MAX_MESSAGE is the glue cap for one frame and one reassembled
   message (passed as parseHead's maxLen; not a book constant). 2048 leaves
   the 8 KiB stack reservation clear of .bss. */
#define MURO_HEADER_LIMIT 4096
#define MURO_BODY_LIMIT 4096
#define BUF_N ((MURO_HEADER_LIMIT) + (MURO_BODY_LIMIT))
#define MURO_WS_MAX_MESSAGE 2048
