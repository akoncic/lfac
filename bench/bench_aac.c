/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright 2026 Antun Koncic */
/*
 * bench_aac: AAC-LC through libfdk-aac, set up the way platforms ship it.
 *
 * "Representative shipping, not best-available": AOT_AAC_LC, CBR, 48 kHz,
 * afterburner on, bandwidth left to the encoder, no SBR and no PS. Output
 * is ADTS.
 *
 * usage: bench_aac <in.wav> <out.aac> <bits-per-second>
 *
 * The input is 16-bit PCM at 48 kHz, one or two channels, which is what
 * bench_condition writes. Prints a JSON object with the library version,
 * every parameter that was set, and the encoder's own delay.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fdk-aac/aacenc_lib.h>
#include <sndfile.h>

int main(int argc, char **argv)
{
    SF_INFO info;
    SNDFILE *in;
    FILE *out;
    HANDLE_AACENCODER enc = NULL;
    AACENC_InfoStruct einfo;
    LIB_INFO lib[FDK_MODULE_LAST];
    const char *version = "unknown";
    short *pcm;
    unsigned char *outbuf;
    long bitrate, bytes = 0, frames = 0;
    int i, done = 0;

    if (argc != 4 || (bitrate = strtol(argv[3], NULL, 10)) <= 0) {
        fputs("usage: bench_aac <in.wav> <out.aac> <bits-per-second>\n", stderr);
        return 3;
    }
    memset(&info, 0, sizeof info);
    in = sf_open(argv[1], SFM_READ, &info);
    out = fopen(argv[2], "wb");
    if (in == NULL || out == NULL || info.samplerate != 48000 || info.channels < 1 ||
        info.channels > 2) {
        fputs("bench_aac: needs 48 kHz input with one or two channels\n", stderr);
        return 3;
    }
    if (aacEncOpen(&enc, 0, (UINT)info.channels) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_AOT, AOT_AAC_LC) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_SAMPLERATE, 48000) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_CHANNELMODE,
                            info.channels == 1 ? MODE_1 : MODE_2) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_CHANNELORDER, 1) != AACENC_OK || /* WAV order */
        aacEncoder_SetParam(enc, AACENC_BITRATEMODE, 0) != AACENC_OK ||  /* CBR */
        aacEncoder_SetParam(enc, AACENC_BITRATE, (UINT)bitrate) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_TRANSMUX, TT_MP4_ADTS) != AACENC_OK ||
        aacEncoder_SetParam(enc, AACENC_AFTERBURNER, 1) != AACENC_OK ||
        aacEncEncode(enc, NULL, NULL, NULL, NULL) != AACENC_OK ||
        aacEncInfo(enc, &einfo) != AACENC_OK) {
        fputs("bench_aac: the encoder refused this configuration\n", stderr);
        return 2;
    }
    pcm = malloc(einfo.frameLength * (size_t)info.channels * sizeof *pcm);
    outbuf = malloc(einfo.maxOutBufBytes);
    if (pcm == NULL || outbuf == NULL) {
        return 3;
    }
    while (!done) {
        AACENC_BufDesc ibuf = {0}, obuf = {0};
        AACENC_InArgs iargs = {0};
        AACENC_OutArgs oargs = {0};
        void *iptr = pcm, *optr = outbuf;
        INT iid = IN_AUDIO_DATA, isize, ielem = (INT)sizeof(short);
        INT oid = OUT_BITSTREAM_DATA, osize = (INT)einfo.maxOutBufBytes, oelem = 1;
        const sf_count_t got = sf_readf_short(in, pcm, einfo.frameLength);
        AACENC_ERROR err;

        isize = (INT)(got * info.channels * (sf_count_t)sizeof(short));
        ibuf.numBufs = 1;
        ibuf.bufs = &iptr;
        ibuf.bufferIdentifiers = &iid;
        ibuf.bufSizes = &isize;
        ibuf.bufElSizes = &ielem;
        obuf.numBufs = 1;
        obuf.bufs = &optr;
        obuf.bufferIdentifiers = &oid;
        obuf.bufSizes = &osize;
        obuf.bufElSizes = &oelem;
        /* A negative count tells the encoder the input has ended, and it
         * then flushes what it holds. */
        iargs.numInSamples = got > 0 ? (INT)(got * info.channels) : -1;
        err = aacEncEncode(enc, &ibuf, &obuf, &iargs, &oargs);
        if (err == AACENC_ENCODE_EOF) {
            done = 1;
        } else if (err != AACENC_OK) {
            fputs("bench_aac: encode failed\n", stderr);
            return 2;
        }
        if (oargs.numOutBytes > 0) {
            if (fwrite(outbuf, 1, (size_t)oargs.numOutBytes, out) != (size_t)oargs.numOutBytes) {
                return 3;
            }
            bytes += oargs.numOutBytes;
            frames++;
        }
    }
    if (fclose(out) != 0) {
        return 3;
    }
    memset(lib, 0, sizeof lib);
    if (aacEncGetLibInfo(lib) == AACENC_OK) {
        for (i = 0; i < FDK_MODULE_LAST; i++) {
            if (lib[i].module_id == FDK_AACENC) {
                version = lib[i].versionStr;
            }
        }
    }
    printf("{\"libfdk_aac_encoder\":\"%s\",\"aot\":\"AOT_AAC_LC\",\"bitrate_mode\":\"CBR\","
           "\"bitrate\":%ld,\"samplerate\":48000,\"channels\":%d,\"afterburner\":1,"
           "\"transmux\":\"ADTS\",\"bandwidth\":\"encoder default\",\"sbr\":false,"
           "\"frame_length\":%u,\"delay_samples\":%u,\"frames\":%ld,\"bytes\":%ld}\n",
           version, bitrate, info.channels, einfo.frameLength, einfo.nDelay, frames, bytes);
    aacEncClose(&enc);
    sf_close(in);
    return 0;
}
