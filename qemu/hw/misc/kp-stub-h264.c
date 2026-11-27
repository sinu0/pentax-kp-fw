/*
 * H.264 codec CPU (control word 0xD0020000, registers 0xD0010000) at function level: only what REC start needs so far.
 * The codec boot (FUN_404140b4, from H264CodecService before StartH264Encode) sets bits 31 and 16 of 0xD0020000 and
 * spins, without yielding, until bits 1..0 read 3; 0xD0020000 is unimplemented (reads 0), so the movie task starved
 * every lower DC task. shortcut: the codec CPU reports ready at once and does nothing; model it in kp-h264 (S1 step 3,
 * docs/movie-qemu-plan.md).
 */
#include "qemu/osdep.h"
#include "kp-hook.h"

#define CODEC_STATE 0x40426B38   /* FUN_40426b38: return R32(0xD0020000) & 3 */
#define RUNNING 3

static bool state(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, RUNNING);
}

/* Log lines for the movie tests: where a REC start got to. */
static bool tap(ARMCPU *cpu, void *opaque)
{
    kp_log("h264: %s\n", (const char *)opaque);
    return false;
}

void kp_stub_h264_init(void)
{
    kp_hook(CODEC_STATE, KP_DC, state, NULL);
    kp_hook(0x408E772C, KP_DC, tap, (void *)"MovieService::SetupMovieMain");
    kp_hook(0x408E6420, KP_DC, tap, (void *)"MovieService::BootH264Codec");
    kp_hook(0x408E3C8C, KP_DC, tap, (void *)"H264CodecService::StartH264Encode");
}
