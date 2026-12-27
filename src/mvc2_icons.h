/* mvc2_icons.h - the button icons in the game's own screens, for the pad in use (mvc2_icons.c). */
#ifndef MVC2_ICONS_H
#define MVC2_ICONS_H
#include <stdint.h>
#include "kernel/nv2a_backend.h"
#define ICONS_W 640                 /* ten icons of 64x64 */
#define ICONS_H 64
#define ICONS_TW 160.0f             /* the part of the game's sheet it stands for, in its texels: 160x16 */
#define ICONS_TH 16.0f
#define ICONS_MEMO_HASH 0x7B01E48Eu
#define ICONS_FONT_HASH 0xD38DD55Fu
/* NULL: draw as the game says. Otherwise the picture (0xAARRGGBB) this draw takes, as (u - du) * scale
 * and (v - dv) * scale; serial changes when the picture does. frame: any count of pictures. */
const uint32_t *mvc2_icons_for(const Nv2aBatch *b, const uint8_t *mem, unsigned frame, unsigned *serial,
                               float *du, float *dv, float *scale);
#endif
