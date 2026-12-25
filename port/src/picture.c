/* picture.c - picture files (.png, .jpg, .bmp) as 32-bit pixels, blue first in memory: borders and the texture pack. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_MAX_DIMENSIONS 16384
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "../../third_party/stb/stb_image.h"

const char *port_path(const char *path, char *out, size_t n);

uint32_t *port_load_picture(const char *path, unsigned *w, unsigned *h)
{
    char b[1100];
    int x, y, n;
    size_t i, k;
    uint8_t *p = stbi_load(port_path(path, b, sizeof b), &x, &y, &n, 4);
    if (!p) return NULL;
    for (i = 0, k = (size_t)x * (size_t)y; i < k; i++) { uint8_t r = p[i * 4]; p[i * 4] = p[i * 4 + 2]; p[i * 4 + 2] = r; }
    *w = (unsigned)x; *h = (unsigned)y;
    return (uint32_t *)(void *)p;
}
