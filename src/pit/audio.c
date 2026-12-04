#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#elif defined(__DOS__)
#include <conio.h>
#include <i86.h>
#elif defined(PIT_HAVE_SYS_SOUNDCARD_H)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <unistd.h>
#endif

#ifdef PIT_HAVE_SDL_AUDIO
#include <SDL.h>
#endif

#include "data.h"
#include "audio.h"
#include "packedio.h"

static unsigned char *read_voice(unsigned id, size_t *size)
{
    FILE *file = pit417_open(NULL, "PITVOC.NDF", "rb");
    if (!file)
        return NULL;
    char header[10], entry[23];
    unsigned char *voice = NULL;
    if (fread(header, 1, sizeof header, file) == sizeof header
        && memcmp(header, "PITVOC", 6) == 0 && read_le16(header + 6) == 400
        && id < 100 && id < read_le16(header + 8)
        && fseek(file, 10 + 23L * id, SEEK_SET) == 0
        && fread(entry, 1, sizeof entry, file) == sizeof entry) {
        uint32_t length = read_le32(entry + 13);
        uint32_t offset = read_le32(entry + 17);
        if (length >= 34 && length <= 65536 && offset >= 2310 && offset <= INT32_MAX
            && fseek(file, (long)offset, SEEK_SET) == 0) {
            voice = malloc(length);
            if (voice && fread(voice, 1, length, file) != length) {
                free(voice);
                voice = NULL;
            }
            *size = length;
        }
    }
    fclose(file);
    return voice;
}

/*
 * Creative Voice 4-bit ADPCM decoder, adapted from SyncTERM's pit_audio.c.
 * Copyright (c) 2026 Stephen Hurd
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */
static size_t voice_payload_size(const unsigned char *voice, size_t size, unsigned *rate)
{
    const char *header = (const char *)voice;
    if (size < 34 || memcmp(header, "Creative Voice File\x1a", 20) != 0
        || read_le16(header + 20) != 26 || voice[26] != 1 || voice[31] != 1)
        return 0;
    size_t length = read_le16(header + 27) + ((size_t)voice[29] << 16);
    if (length < 3 || length > size - 31 || voice[30 + length] != 0)
        return 0;
    *rate = 1000000u / (256u - voice[30]);
    return length - 2;
}

static unsigned char *decode_voice(const unsigned char *voice, size_t size,
    size_t *count, unsigned *rate)
{
    size_t payload = voice_payload_size(voice, size, rate);
    if (!payload)
        return NULL;
    *count = 1 + 2 * (payload - 1);
    unsigned char *pcm = malloc(*count);
    if (!pcm)
        return NULL;
    int predictor = 128, shift = 0;
    pcm[0] = voice[32];
    for (size_t i = 1; i < *count; ++i) {
        unsigned packed = voice[33 + (i - 1) / 2];
        unsigned nibble = i % 2 ? packed >> 4 : packed & 15;
        int magnitude = (int)(nibble & 7);
        int delta = magnitude << shift;
        predictor += nibble & 8 ? -delta : delta;
        if (predictor < 0)
            predictor = 0;
        if (predictor > 255)
            predictor = 255;
        pcm[i] = (unsigned char)predictor;
        if (magnitude >= 5 && shift < 3)
            ++shift;
        else if (!magnitude && shift)
            --shift;
    }
    return pcm;
}

#if defined(__DOS__)
static const uint16_t speaker_patterns[16] = {
    0x00ff, 0x01ff, 0x03ff, 0x07ff, 0x0fff, 0x1fff, 0x3fff, 0x7fff,
    0x00fe, 0x007e, 0x003e, 0x001e, 0x000e, 0x0006, 0x0002, 0x0000
};

/* Keep the PIT channel 0 latch and both byte reads together. */
static uint16_t speaker_timer(void);
#pragma aux speaker_timer = \
    "pushfd" \
    "cli" \
    "xor al, al" \
    "out 43h, al" \
    "in al, 40h" \
    "mov ah, al" \
    "in al, 40h" \
    "xchg al, ah" \
    "popfd" \
    value [ax] modify exact [ax];

static void play_speaker_level(const unsigned char pulses[16], uint16_t deadline)
{
    do {
        for (unsigned i = 0; i < 16; ++i)
            outp(0x61, pulses[i]);
    } while ((uint16_t)(speaker_timer() - deadline) < 0x8000u);
}

/* 32-bit version of James Berry's VOC2SPK.ASM, based in part on
 * Tom Moran's PCSOUND.ASM. The stock player uses packed nibbles as
 * speaker levels, starting with the VOC reference byte. */
static void play_speaker(const unsigned char *payload, size_t size, unsigned rate)
{
    unsigned char levels[16][16];
    unsigned saved_port = inp(0x61);
    for (unsigned level = 0; level < 16; ++level) {
        uint16_t pattern = speaker_patterns[level];
        for (unsigned i = 0; i < 16; ++i) {
            levels[level][i] = (unsigned char)((saved_port & ~2u) | (pattern & 2u));
            pattern = (uint16_t)((pattern >> 1) | (pattern << 15));
        }
    }

    /* Stock halves the VOC rate before converting it to timer counts. */
    unsigned counts = 1193180u / (rate / 2);
    uint16_t deadline = speaker_timer();
    for (size_t i = 0; i < size; ++i) {
        unsigned packed = payload[i];
        deadline = (uint16_t)(deadline - counts);
        play_speaker_level(levels[packed >> 4], deadline);
        deadline = (uint16_t)(deadline - counts);
        play_speaker_level(levels[packed & 15], deadline);
    }
    outp(0x61, saved_port);
}

static bool wait_port(unsigned port, unsigned mask, unsigned value)
{
    for (unsigned i = 0; i < 4096; ++i) {
        if ((inp(port) & mask) == value)
            return true;
    }
    return false;
}

static bool dsp_write(unsigned base, unsigned data)
{
    if (!wait_port(base + 0x0c, 0x80, 0))
        return false;
    outp(base + 0x0c, data);
    return true;
}

static bool play_pcm(unsigned char *pcm, size_t count, unsigned rate, unsigned base)
{
    if (base < 0x210 || base > 0x280 || base % 16 != 0)
        return false;
    outp(base + 6, 1);
    delay(1);
    outp(base + 6, 0);
    if (!wait_port(base + 0x0e, 0x80, 0x80) || inp(base + 0x0a) != 0xaa
        || !dsp_write(base, 0xd1))
        return false;

    /* Pace direct DAC writes with PIT channel 2. No DMA or IRQ is needed. */
    unsigned speaker = inp(0x61);
    unsigned ticks = 1193182u / rate;
    outp(0x61, (speaker | 1) & ~2u);
    outp(0x43, 0xb0);
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        outp(0x42, ticks & 0xff);
        outp(0x42, ticks >> 8);
        if (!dsp_write(base, 0x10) || !dsp_write(base, pcm[i])
            || !wait_port(0x61, 0x20, 0x20)) {
            ok = false;
            break;
        }
    }
    dsp_write(base, 0xd3);
    outp(0x61, speaker);
    return ok;
}
#else
#ifdef PIT_HAVE_SDL_AUDIO
static bool play_sdl(unsigned char *pcm, size_t count, unsigned rate)
{
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
        return false;
    SDL_AudioSpec requested = {0}, actual = {0};
    requested.freq = (int)rate;
    requested.format = AUDIO_U8;
    requested.channels = 1;
    requested.samples = 128;
    SDL_AudioDeviceID audio = SDL_OpenAudioDevice(NULL, 0, &requested, &actual, 0);
    bool ok = false;
    if (audio) {
        ok = SDL_QueueAudio(audio, pcm, (Uint32)count) == 0;
        if (ok) {
            Uint32 started = SDL_GetTicks();
            Uint32 limit = (Uint32)(1000 * count / rate) + 500;
            SDL_PauseAudioDevice(audio, 0);
            while (SDL_GetQueuedAudioSize(audio) != 0 && SDL_GetTicks() - started < limit)
                SDL_Delay(1);
            ok = SDL_GetQueuedAudioSize(audio) == 0;
            if (ok)
                SDL_Delay((1000u * actual.samples + rate - 1) / rate);
        }
        SDL_CloseAudioDevice(audio);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return ok;
}
#endif

static bool play_pcm(unsigned char *pcm, size_t count, unsigned rate)
{
#ifdef PIT_HAVE_SDL_AUDIO
    if (play_sdl(pcm, count, rate))
        return true;
#endif
#ifdef _WIN32
    HWAVEOUT audio;
    WAVEFORMATEX format = {WAVE_FORMAT_PCM, 1, rate, rate, 1, 8, 0};
    if (waveOutOpen(&audio, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        return false;
    WAVEHDR buffer = {0};
    buffer.lpData = (char *)pcm;
    buffer.dwBufferLength = (DWORD)count;
    bool ok = waveOutPrepareHeader(audio, &buffer, sizeof buffer) == MMSYSERR_NOERROR;
    if (ok) {
        ok = waveOutWrite(audio, &buffer, sizeof buffer) == MMSYSERR_NOERROR;
        while (ok && !(buffer.dwFlags & WHDR_DONE))
            Sleep(1);
        waveOutUnprepareHeader(audio, &buffer, sizeof buffer);
    }
    waveOutClose(audio);
    return ok;
#elif defined(PIT_HAVE_SYS_SOUNDCARD_H)
    int audio = open("/dev/dsp", O_WRONLY);
    if (audio < 0)
        return false;
    int format = AFMT_U8, channels = 1, speed = (int)rate;
    bool ok = ioctl(audio, SNDCTL_DSP_SETFMT, &format) == 0 && format == AFMT_U8
        && ioctl(audio, SNDCTL_DSP_CHANNELS, &channels) == 0 && channels == 1
        && ioctl(audio, SNDCTL_DSP_SPEED, &speed) == 0;
    size_t written = 0;
    while (ok && written < count) {
        ssize_t n = write(audio, pcm + written, count - written);
        if (n > 0)
            written += (size_t)n;
        else if (n == 0 || errno != EINTR)
            ok = false;
    }
    if (ok)
        ok = ioctl(audio, SNDCTL_DSP_SYNC, 0) == 0;
    return close(audio) == 0 && ok;
#else
    (void)pcm;
    (void)count;
    (void)rate;
    return false;
#endif
}
#endif

const char *pit417_play_effect(unsigned id, enum pit417_sound_device device, unsigned address)
{
    if (device == PIT417_SOUND_OFF)
        return NULL;
    if ((unsigned)device > PIT417_SOUND_BLASTER_PRO)
        return "Select a sound device first.";
#ifndef __DOS__
    (void)address;
#endif
    size_t size, count;
    unsigned rate;
    unsigned char *voice = read_voice(id, &size);
    if (!voice)
        return "Cannot read sound in PITVOC.NDF.";
#ifdef __DOS__
    if (device == PIT417_SOUND_PC_SPEAKER) {
        const char *header = (const char *)voice;
        size_t payload = voice_payload_size(voice, size, &rate);
        if (payload && read_le16(header + 24) == (uint16_t)(0x1233u - read_le16(header + 22))) {
            play_speaker(voice + 32, payload, rate);
            free(voice);
            return NULL;
        }
        free(voice);
        return "Cannot decode sound effect.";
    }
#endif
    /* PCM output decodes the VOC at its recorded rate. */
    unsigned char *pcm = decode_voice(voice, size, &count, &rate);
    free(voice);
    if (!pcm)
        return "Cannot decode sound effect.";
#ifdef __DOS__
    bool ok = play_pcm(pcm, count, rate, address);
#else
    bool ok = play_pcm(pcm, count, rate);
#endif
    free(pcm);
    return ok ? NULL : "Sound output unavailable.";
}


bool pit417_play_tone(unsigned frequency, unsigned milliseconds)
{
#ifdef __DOS__
    (void)frequency;
    (void)milliseconds;
    return false;
#else
    enum { RATE = 22050 };
    if (!frequency || frequency >= RATE / 2 || !milliseconds || milliseconds > 10000)
        return false;
    const size_t count = RATE * milliseconds / 1000;
    unsigned char *tone = malloc(count);
    if (!tone)
        return false;
    unsigned phase = 0;
    for (size_t n = 0; n < count; ++n) {
        tone[n] = phase < RATE / 2 ? 176 : 80;
        phase += frequency;
        if (phase >= RATE)
            phase -= RATE;
    }
    bool played = play_pcm(tone, count, RATE);
    free(tone);
    return played;
#endif
}
