/* The audio decoders behind custom music (src/mvc2_music.c), compiled on their own so their warnings stay here.
 * dr_wav and dr_mp3 (mackron/dr_libs) and stb_vorbis (nothings/stb): public domain or MIT No Attribution, see
 * third_party/AUDIO_DECODERS.txt. Only their in-memory APIs are used. */
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "../third_party/dr_libs/dr_wav.h"
#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "../third_party/dr_libs/dr_mp3.h"
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include "../third_party/stb/stb_vorbis.c"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
