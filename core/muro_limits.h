/* Written by scripts/emit.sh. The books this script emits use the same pair.
   MURO_WS_MAX_MESSAGE is the glue cap for one frame and one reassembled
   message. The books take it as parseHead's maxLen. It is not a book
   constant. 2048 leaves the 8 KiB stack reservation clear of .bss. */
#define MURO_HEADER_LIMIT 4096
#define MURO_BODY_LIMIT 4096
#define BUF_N ((MURO_HEADER_LIMIT) + (MURO_BODY_LIMIT))
#define MURO_WS_MAX_MESSAGE 2048
