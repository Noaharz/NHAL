/* audio.decode – Vorbis: Platzhalter, bis der Decoder fertig ist. */
#include "codecs.h"

nhal_status nhal_vorbis_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info) {
    (void)p;
    (void)n;
    (void)a;
    info->container = NHAL_AUDIO_CONTAINER_OGG;
    return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Vorbis erkannt – noch kein Decoder");
}

nhal_status nhal_vorbis_decode(const uint8_t* p, size_t n, const nhal_allocator* a, float* out, uint64_t capacity,
                            uint64_t* written) {
    nhal_audio_file_info info;
    (void)out;
    (void)capacity;
    *written = 0;
    return nhal_vorbis_probe(p, n, a, &info);
}
