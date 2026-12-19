#include "mp3_reader.h"
#include "audio_dsp.h"
#include "crypt_helpers.h"
#include "hal_hw.h"
#include "hal_paths.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "SDL2/SDL.h"
#ifdef PLATFORM_MIYOOMINI
#ifndef MPG123_NO_LARGENAME
#define MPG123_NO_LARGENAME
#endif
#include "mpg123/mpg123.h"
#else
#include <mpg123.h>
#endif

#include "utils/file.h"
#include "utils/str.h"

#define MP3_AUDIO_SAMPLE_RATE 44100
#define MP3_AUDIO_CHANNELS 2
#define MP3_AUDIO_BUFFER_SAMPLES 8192
#define AUDIO_SMOOTH_FADE_MS 150
#define AUDIO_START_FADE_MS 60
#define AUDIO_DECLICK_SAMPLES 256

#define MI_AO_SEND_OVERHEAD_BYTES 128u
#define MI_AO_BACKPRESSURE_HEADROOM_BYTES 256u
#define MI_AO_BACKPRESSURE_STEP_US 5000u
#define MI_AO_BACKPRESSURE_MAX_ITERS 40

#define MP3_CACHE_MAGIC 0x43333350u // "MP3C"
#define MP3_CACHE_VERSION 1
#define MP3_CACHE_HEADER_SIZE (sizeof(uint32_t) + sizeof(int) + sizeof(off_t) + sizeof(double) + sizeof(off_t) + sizeof(size_t))
#define MP3_CACHE_MAX_FILL 200000
#define AUDIO_DURATION_CACHE_SIZE 128

static const int mpeg1Layer3Bitrates[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
static const int mpeg2Layer3Bitrates[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};

// Persistent reusable mpg123 decoder handle (allocated once in mp3_reader_init).
static mpg123_handle *mpgPoolHandle = NULL;
static bool mpgStreamOpen = false;
static int mpgFd = -1;

// Playback state protected by audioMutex (never hold audioMutex across SDL_*Audio calls!).
static pthread_mutex_t audioMutex = PTHREAD_MUTEX_INITIALIZER;
static double musicDuration = 0.0;
static double currentPosition = 0.0;
static bool isPlaying = false;
static bool isPaused = false;
static bool isFinished = true;
static bool seekRequested = false;
static double seekTarget = 0.0;
static AudioDspState audioDsp;
// Sample-accurate anti-pop de-clicker state (protected by audioMutex).
static int16_t lastOutSample[MP3_AUDIO_CHANNELS] = {0, 0};
static bool declickActive = false;
static int16_t declickStart[MP3_AUDIO_CHANNELS] = {0, 0};

// SDL audio hardware device state (main-thread only; never mutated while holding audioMutex).
// Opened ONCE at 44100 Hz / 2ch / 8192 samples in mp3_reader_init() and kept open until quit
// (Miyoo libSDL2 MMIYOO_CloseDevice omits MI_AO_ClrPubAttr and MMIYOO_OpenDevice/MI_AO_SendFrame
// fail on mono/non-44.1kHz reopens; pausing via SDL_PauseAudio(1) stops decode/DSP when idle).
static bool sdlAudioOpened = false;
static bool sdlAudioPaused = true;
#ifdef PLATFORM_MIYOOMINI
typedef struct {
    uint32_t u32ChnTotalNum;
    uint32_t u32ChnFreeNum;
    uint32_t u32ChnBusyNum;
} Mp3MiAoChnState;

typedef int32_t (*Mp3MiAoQueryChnStatFn)(int32_t aoDevId, int32_t aoChn, Mp3MiAoChnState *pstStatus);

static bool miSysInitAttempted = false;
static Mp3MiAoQueryChnStatFn miAoQueryChnStatFn = NULL;
#endif

typedef struct {
    uint64_t hash;
    double duration;
} audioDurationCacheEntry;

static audioDurationCacheEntry audioDurationCache[AUDIO_DURATION_CACHE_SIZE];

static void mp3_lockOutputFormat(mpg123_handle *handle) {
    if (handle == NULL) return;
    mpg123_format_none(handle);
    mpg123_format(handle, MP3_AUDIO_SAMPLE_RATE, MPG123_STEREO, MPG123_ENC_SIGNED_16);
}

static bool mp3_hasDecoder(const char *name) {
    const char **decs = mpg123_supported_decoders();
    if (decs == NULL) {
        return false;
    }
    for (size_t i = 0; decs[i] != NULL; ++i) {
        if (strcmp(decs[i], name) == 0) {
            return true;
        }
    }
    return false;
}

static mpg123_handle *mp3_createDecoderHandle(void) {
    int err = 0;
    mpg123_handle *handle = NULL;
    // Prefer ARM NEON decoder when compiled into libmpg123; fall back cleanly otherwise.
    if (mp3_hasDecoder("NEON")) {
        handle = mpg123_new("NEON", &err);
    }
    if (handle == NULL) {
        handle = mpg123_new(NULL, &err);
    }
    if (handle != NULL) {
        mp3_lockOutputFormat(handle);
    }
    return handle;
}

#ifdef PLATFORM_MIYOOMINI
// When SDL_INIT_VIDEO is bypassed (direct /dev/fb0 presenter), libSDL2's fb_init() no longer runs.
// Call MI_SYS_Init() once BEFORE SDL_InitSubSystem(SDL_INIT_AUDIO) / SDL_OpenAudio() so MI_AO works cleanly.
static void audio_ensureMiSysInit(void) {
    if (miSysInitAttempted) {
        return;
    }
    miSysInitAttempted = true;

    const char *candidates[] = { NULL, "libmi_sys.so", "/config/lib/libmi_sys.so" };
    void *sym = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        void *lib = SDL_LoadObject(candidates[i]);
        if (lib == NULL) {
            fprintf(stderr, "[mp3_reader] SDL_LoadObject(%s) failed: %s\n",
                    candidates[i] != NULL ? candidates[i] : "NULL", SDL_GetError());
            continue;
        }
        sym = SDL_LoadFunction(lib, "MI_SYS_Init");
        if (sym != NULL) {
            break;
        }
        fprintf(stderr, "[mp3_reader] SDL_LoadFunction(%s, MI_SYS_Init) failed: %s\n",
                candidates[i] != NULL ? candidates[i] : "NULL", SDL_GetError());
        if (candidates[i] != NULL) {
            SDL_UnloadObject(lib);
        }
    }

    if (sym == NULL) {
        fprintf(stderr, "[mp3_reader] MI_SYS_Init symbol not found\n");
        hal_writeLog("mp3_reader", "MI_SYS_Init symbol not found");
        return;
    }

    int (*miSysInitFn)(void) = NULL;
    memcpy(&miSysInitFn, &sym, sizeof(miSysInitFn));
    int rc = miSysInitFn();
    if (rc != 0) {
        fprintf(stderr, "[mp3_reader] MI_SYS_Init() failed: 0x%08x\n", (unsigned) rc);
        hal_writeLog("mp3_reader", "MI_SYS_Init failed");
    }
}

// Resolve MI_AO_QueryChnStat once at init (pure read-only ioctl 0xc014690a in libmi_ao.so).
// Used for ring-buffer backpressure in audio_callback so MMIYOO_PlayDevice's 175ms loop +
// MI_AO_SendFrame(..., s32MilliSec=1) never returns MI_AO_ERR_NOBUF and drops Buffer #0's fade-in.
static void audio_resolveMiAoQueryStat(void) {
    if (miAoQueryChnStatFn != NULL) {
        return;
    }

    const char *candidates[] = { NULL, "libmi_ao.so", "/config/lib/libmi_ao.so" };
    void *sym = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        void *lib = SDL_LoadObject(candidates[i]);
        if (lib == NULL) {
            continue;
        }
        sym = SDL_LoadFunction(lib, "MI_AO_QueryChnStat");
        if (sym != NULL) {
            break;
        }
        if (candidates[i] != NULL) {
            SDL_UnloadObject(lib);
        }
    }

    if (sym != NULL) {
        memcpy(&miAoQueryChnStatFn, &sym, sizeof(miAoQueryChnStatFn));
    }
}

// Called AFTER unlocking audioMutex when audio_callback emitted active audio or a de-click tail.
// Sleeps in 5ms steps (max 200ms) while MI_AO DMA ring buffer free space is <= (len + 128 + 256) B
// so MI_AO_SendFrame(0, 0, &frame, 1) succeeds on try #0 instead of dropping the buffer.
static void audio_waitMiAoBufferReady(size_t frameBytes) {
    Mp3MiAoQueryChnStatFn queryFn = miAoQueryChnStatFn;
    if (queryFn == NULL || frameBytes == 0) {
        return;
    }
    uint32_t minRequired = (uint32_t) frameBytes + MI_AO_SEND_OVERHEAD_BYTES;
    uint32_t targetFree = minRequired + MI_AO_BACKPRESSURE_HEADROOM_BYTES;
    for (int iter = 0; iter < MI_AO_BACKPRESSURE_MAX_ITERS; ++iter) {
        Mp3MiAoChnState st;
        memset(&st, 0, sizeof(st));
        if (queryFn(0, 0, &st) != 0) {
            return;
        }
        if (st.u32ChnTotalNum <= minRequired || st.u32ChnFreeNum > targetFree) {
            return;
        }
        usleep(MI_AO_BACKPRESSURE_STEP_US);
    }
}
#endif

static int mp3_frame_bitrate(const uint8_t *data, size_t length) {
    int bitrateKbps = -1;
    for (size_t offset = 0; offset + 3 < length && bitrateKbps < 0; ++offset) {
        uint8_t b0 = data[offset];
        uint8_t b1 = data[offset + 1];
        uint8_t b2 = data[offset + 2];
        if (b0 != 0xFF || (b1 & 0xF0) != 0xF0) {
            continue;
        }
        int version = (b1 >> 3) & 0x03;
        int layer = (b1 >> 1) & 0x03;
        int bitRateIndex = (b2 >> 4) & 0x0F;
        int sampleRateIndex = (b2 >> 2) & 0x03;
        if (layer != 1 || bitRateIndex == 0 || bitRateIndex == 15 || sampleRateIndex == 3) {
            continue;
        }
        if (version == 3) {
            bitrateKbps = mpeg1Layer3Bitrates[bitRateIndex];
        } else if (version == 1 || version == 0) {
            bitrateKbps = mpeg2Layer3Bitrates[bitRateIndex];
        }
    }
    return bitrateKbps;
}

static double mp3_duration_estimate(const char *path) {
    double duration = -1.0;
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        struct stat fileStat;
        if (fstat(fd, &fileStat) == 0) {
            off_t fileSize = fileStat.st_size;
            uint8_t buffer[4096];
            ssize_t bytesRead = read(fd, buffer, sizeof(buffer));

            if (bytesRead >= 4 && fileSize >= bytesRead) {
                off_t audioStart = 0;
                if (bytesRead >= 10 && buffer[0] == 'I' && buffer[1] == 'D' && buffer[2] == '3') {
                    audioStart = 10
                               + ((off_t) (buffer[6] & 0x7F) << 21)
                               + ((off_t) (buffer[7] & 0x7F) << 14)
                               + ((off_t) (buffer[8] & 0x7F) << 7)
                               + (off_t) (buffer[9] & 0x7F);
                    if ((buffer[5] & 0x10) != 0) {
                        audioStart += 10;
                    }
                }

                if (audioStart < fileSize) {
                    off_t audioEnd = fileSize;
                    if (fileSize >= 128) {
                        uint8_t tail[128];
                        if (lseek(fd, -128, SEEK_END) >= 0 &&
                            read(fd, tail, sizeof(tail)) == 128 &&
                            tail[0] == 'T' && tail[1] == 'A' && tail[2] == 'G') {
                            audioEnd -= 128;
                        }
                    }

                    uint8_t frameBuffer[4096];
                    off_t frameRead = 0;
                    if (audioStart < bytesRead) {
                        frameRead = bytesRead - audioStart;
                        memcpy(frameBuffer, buffer + audioStart, (size_t) frameRead);
                    } else if (lseek(fd, audioStart, SEEK_SET) >= 0) {
                        ssize_t frameBytes = read(fd, frameBuffer, sizeof(frameBuffer));
                        if (frameBytes > 0) frameRead = frameBytes;
                    }

                    off_t middlePosition = audioStart + (audioEnd - audioStart) / 2;
                    uint8_t middleBuffer[4096];
                    ssize_t middleRead = 0;
                    if (lseek(fd, middlePosition, SEEK_SET) >= 0) {
                        middleRead = read(fd, middleBuffer, sizeof(middleBuffer));
                    }

                    int firstBitrateKbps = mp3_frame_bitrate(frameBuffer, (size_t) frameRead);
                    int middleBitrateKbps = (middleRead > 3) ? mp3_frame_bitrate(middleBuffer, (size_t) middleRead) : -1;

                    if (firstBitrateKbps > 0 && middleBitrateKbps == firstBitrateKbps && audioEnd - audioStart >= 4) {
                        duration = ((double) (audioEnd - audioStart) * 8.0) / ((double) firstBitrateKbps * 1000.0);
                        if (duration <= 0.0) duration = -1.0;
                    }
                }
            }
        }
        close(fd);
    }
    return duration;
}

static void mp3_scanCacheDir(char *out, size_t outSize) {
    hal_path(out, outSize, ".cache/mp3scan");
}

static void mp3_scanCachePath(const char *path, const char *suffix, char *out, size_t outSize) {
    char dir[512];
    mp3_scanCacheDir(dir, sizeof(dir));
    char md5[33];
    md5_string(path, md5);
    snprintf(out, outSize, "%s/%s%s", dir, md5, suffix);
}

static double mp3_scanCache_get(const char *path, mpg123_handle *handle) {
    struct stat fileStat;
    if (stat(path, &fileStat) != 0 || fileStat.st_size <= 0) return -1.0;
    off_t fileSize = fileStat.st_size;

    char cachePath[600];
    mp3_scanCachePath(path, ".cache", cachePath, sizeof(cachePath));
    if (!exists(cachePath)) return -1.0;

    FILE *fp = fopen(cachePath, "rb");
    if (fp == NULL) return -1.0;

    uint32_t magic = 0;
    int version = 0;
    off_t cachedFileSize = 0;
    double duration = -1.0;
    off_t step = 0;
    size_t fill = 0;
    bool headerOk = fread(&magic, sizeof(magic), 1, fp) == 1 &&
                    fread(&version, sizeof(version), 1, fp) == 1 &&
                    fread(&cachedFileSize, sizeof(cachedFileSize), 1, fp) == 1 &&
                    fread(&duration, sizeof(duration), 1, fp) == 1 &&
                    fread(&step, sizeof(step), 1, fp) == 1 &&
                    fread(&fill, sizeof(fill), 1, fp) == 1;
    if (!headerOk || magic != MP3_CACHE_MAGIC || version != MP3_CACHE_VERSION ||
        cachedFileSize != fileSize || duration <= 0.0 || fill == 0 || fill > MP3_CACHE_MAX_FILL) {
        fclose(fp);
        return -1.0;
    }

    off_t *offsets = (off_t *) malloc(fill * sizeof(off_t));
    if (offsets == NULL) {
        fclose(fp);
        return -1.0;
    }
    if (fseek(fp, (long) MP3_CACHE_HEADER_SIZE, SEEK_SET) != 0 ||
        fread(offsets, sizeof(off_t), fill, fp) != fill) {
        free(offsets);
        fclose(fp);
        return -1.0;
    }
    fclose(fp);

    if (mpg123_set_index(handle, offsets, step, fill) != MPG123_OK) {
        free(offsets);
        return -1.0;
    }
    free(offsets);
    return duration;
}

static void mp3_scanCache_set(const char *path, mpg123_handle *handle, double duration) {
    if (duration <= 0.0) return;
    struct stat fileStat;
    if (stat(path, &fileStat) != 0 || fileStat.st_size <= 0) return;
    off_t fileSize = fileStat.st_size;

    off_t *offsets = NULL;
    off_t step = 0;
    size_t fill = 0;
    if (mpg123_index(handle, &offsets, &step, &fill) != MPG123_OK ||
        offsets == NULL || fill == 0 || fill > MP3_CACHE_MAX_FILL) {
        return;
    }

    char dir[512];
    mp3_scanCacheDir(dir, sizeof(dir));
    mkdirs(dir);

    char cachePath[600];
    char tempPath[600];
    mp3_scanCachePath(path, ".cache", cachePath, sizeof(cachePath));
    mp3_scanCachePath(path, ".cache.tmp", tempPath, sizeof(tempPath));

    FILE *fp = fopen(tempPath, "wb");
    if (fp == NULL) return;

    uint32_t magic = MP3_CACHE_MAGIC;
    int version = MP3_CACHE_VERSION;
    bool ok = fwrite(&magic, sizeof(magic), 1, fp) == 1 &&
              fwrite(&version, sizeof(version), 1, fp) == 1 &&
              fwrite(&fileSize, sizeof(fileSize), 1, fp) == 1 &&
              fwrite(&duration, sizeof(duration), 1, fp) == 1 &&
              fwrite(&step, sizeof(step), 1, fp) == 1 &&
              fwrite(&fill, sizeof(fill), 1, fp) == 1 &&
              fwrite(offsets, sizeof(off_t), fill, fp) == fill;
    if (ok) {
        fflush(fp);
        fsync(fileno(fp));
    }
    if (fclose(fp) != 0 || !ok) {
        remove(tempPath);
        return;
    }
    if (rename(tempPath, cachePath) != 0) {
        remove(tempPath);
    }
}

static off_t mp3_frameForTime(mpg123_handle *handle, double seconds) {
    if (seconds <= 0.0) return 0;
    double tpf = mpg123_tpf(handle);
    if (tpf > 0.0) return (off_t) (seconds / tpf);
    return mpg123_timeframe(handle, seconds);
}

static inline int16_t audio_clampS16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t) v;
}

static void audio_armDeclickLocked(void) {
    if (lastOutSample[0] != 0 || lastOutSample[1] != 0) {
        declickActive = true;
        declickStart[0] = lastOutSample[0];
        declickStart[1] = lastOutSample[1];
    } else {
        declickActive = false;
        declickStart[0] = 0;
        declickStart[1] = 0;
    }
}

// Smoothly ramp (startL, startR) -> (0, 0) over rampFrames, additively blended into samples.
static void audio_blendDeclickRamp(int16_t *samples, size_t totalFrames, int16_t startL, int16_t startR) {
    if (samples == NULL || totalFrames == 0 || (startL == 0 && startR == 0)) {
        return;
    }
    size_t rampFrames = (totalFrames < AUDIO_DECLICK_SAMPLES) ? totalFrames : AUDIO_DECLICK_SAMPLES;
    int32_t denom = (int32_t) rampFrames;
    for (size_t f = 0; f < rampFrames; ++f) {
        int32_t num = (int32_t) (rampFrames - 1u - f);
        int32_t tailL = ((int32_t) startL * num) / denom;
        int32_t tailR = ((int32_t) startR * num) / denom;
        size_t idx = f * 2u;
        samples[idx] = audio_clampS16((int32_t) samples[idx] + tailL);
        samples[idx + 1u] = audio_clampS16((int32_t) samples[idx + 1u] + tailR);
    }
}

// Smoothly eliminate any step discontinuity when an MP3 ends mid-buffer (done < len).
static void audio_taperPartialEnd(int16_t *samples, size_t doneFrames, size_t totalFrames) {
    if (samples == NULL || doneFrames == 0 || doneFrames >= totalFrames) {
        return;
    }
    int16_t endL = samples[(doneFrames - 1u) * 2u];
    int16_t endR = samples[(doneFrames - 1u) * 2u + 1u];
    if (endL == 0 && endR == 0) {
        return;
    }
    size_t remFrames = totalFrames - doneFrames;
    if (remFrames >= 32u) {
        // Ramp into the zero-padded remainder so decoded audio is untouched and ends at 0.
        audio_blendDeclickRamp(samples + doneFrames * 2u, remFrames, endL, endR);
    } else {
        // Too little trailing room: gently taper the final decoded samples down to 0.
        size_t taperFrames = (doneFrames < AUDIO_DECLICK_SAMPLES) ? doneFrames : AUDIO_DECLICK_SAMPLES;
        size_t startFrame = doneFrames - taperFrames;
        int32_t denom = (int32_t) taperFrames;
        for (size_t i = 0; i < taperFrames; ++i) {
            int32_t num = (int32_t) (taperFrames - 1u - i);
            size_t idx = (startFrame + i) * 2u;
            samples[idx] = (int16_t) (((int32_t) samples[idx] * num) / denom);
            samples[idx + 1u] = (int16_t) (((int32_t) samples[idx + 1u] * num) / denom);
        }
    }
}

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    (void) userdata;
    if (stream == NULL || len <= 0) {
        return;
    }

    size_t frameBytes = sizeof(int16_t) * (size_t) MP3_AUDIO_CHANNELS;
    size_t totalFrames = (size_t) len / frameBytes;
    int16_t *samples = (int16_t *) (void *) stream;
    bool emittedActiveAudio = false;

    pthread_mutex_lock(&audioMutex);
    if (mpgStreamOpen && mpgPoolHandle != NULL && seekRequested) {
        seekRequested = false;
        off_t frame = mp3_frameForTime(mpgPoolHandle, seekTarget);
        if (mpg123_seek_frame(mpgPoolHandle, frame, SEEK_SET) >= 0) {
            currentPosition = seekTarget;
            audio_armDeclickLocked();
            if (audioDsp.fadeAction != AUDIO_DSP_FADE_SLEEP) {
                audioDsp.gainCurrent = 0.0f;
                audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_NONE);
            }
        }
    }
    if (!mpgStreamOpen || mpgPoolHandle == NULL || isPaused || isFinished) {
        memset(stream, 0, (size_t) len);
        if (declickActive && totalFrames > 0) {
            audio_blendDeclickRamp(samples, totalFrames, declickStart[0], declickStart[1]);
            declickActive = false;
            declickStart[0] = 0;
            declickStart[1] = 0;
            lastOutSample[0] = samples[(totalFrames - 1u) * 2u];
            lastOutSample[1] = samples[(totalFrames - 1u) * 2u + 1u];
            emittedActiveAudio = true;
        } else {
            declickActive = false;
            declickStart[0] = 0;
            declickStart[1] = 0;
            lastOutSample[0] = 0;
            lastOutSample[1] = 0;
        }
        pthread_mutex_unlock(&audioMutex);
#ifdef PLATFORM_MIYOOMINI
        if (emittedActiveAudio) {
            audio_waitMiAoBufferReady((size_t) len);
        }
#endif
        return;
    }

    size_t done = 0;
    int result = mpg123_decode(mpgPoolHandle, NULL, 0, stream, (size_t) len, &done);
    if (result == MPG123_NEW_FORMAT && done == 0) {
        result = mpg123_decode(mpgPoolHandle, NULL, 0, stream, (size_t) len, &done);
    }
    if (result == MPG123_OK || result == MPG123_NEW_FORMAT) {
        if (done > 0) {
            AudioDspResult dspRes = audio_dsp_processPcm(&audioDsp, stream, done, len, MP3_AUDIO_CHANNELS);
            if (dspRes.requestPause) {
                isPaused = true;
            }
            if (done < (size_t) len) {
                memset(stream + done, 0, (size_t) len - done);
                audio_taperPartialEnd(samples, done / frameBytes, totalFrames);
            }
            if (declickActive && totalFrames > 0) {
                audio_blendDeclickRamp(samples, totalFrames, declickStart[0], declickStart[1]);
                declickActive = false;
                declickStart[0] = 0;
                declickStart[1] = 0;
            }
            if (totalFrames > 0) {
                lastOutSample[0] = samples[(totalFrames - 1u) * 2u];
                lastOutSample[1] = samples[(totalFrames - 1u) * 2u + 1u];
            }
            currentPosition += (double) done / (2.0 * (double) MP3_AUDIO_CHANNELS * (double) MP3_AUDIO_SAMPLE_RATE);
            emittedActiveAudio = true;
        } else {
            memset(stream, 0, (size_t) len);
            int16_t startL = declickActive ? declickStart[0] : lastOutSample[0];
            int16_t startR = declickActive ? declickStart[1] : lastOutSample[1];
            declickActive = false;
            declickStart[0] = 0;
            declickStart[1] = 0;
            if ((startL != 0 || startR != 0) && totalFrames > 0) {
                audio_blendDeclickRamp(samples, totalFrames, startL, startR);
                lastOutSample[0] = samples[(totalFrames - 1u) * 2u];
                lastOutSample[1] = samples[(totalFrames - 1u) * 2u + 1u];
                emittedActiveAudio = true;
            } else {
                lastOutSample[0] = 0;
                lastOutSample[1] = 0;
            }
        }
    } else {
        isFinished = true;
        isPlaying = false;
        if (audioDsp.fadeAction == AUDIO_DSP_FADE_SLEEP) {
            audioDsp.sleepFadeCompleted = true;
            audioDsp.fadeAction = AUDIO_DSP_FADE_NONE;
        }
        memset(stream, 0, (size_t) len);
        int16_t startL = declickActive ? declickStart[0] : lastOutSample[0];
        int16_t startR = declickActive ? declickStart[1] : lastOutSample[1];
        declickActive = false;
        declickStart[0] = 0;
        declickStart[1] = 0;
        if ((startL != 0 || startR != 0) && totalFrames > 0) {
            audio_blendDeclickRamp(samples, totalFrames, startL, startR);
            lastOutSample[0] = samples[(totalFrames - 1u) * 2u];
            lastOutSample[1] = samples[(totalFrames - 1u) * 2u + 1u];
            emittedActiveAudio = true;
        } else {
            lastOutSample[0] = 0;
            lastOutSample[1] = 0;
        }
    }
    pthread_mutex_unlock(&audioMutex);

#ifdef PLATFORM_MIYOOMINI
    if (emittedActiveAudio) {
        audio_waitMiAoBufferReady((size_t) len);
    }
#else
    (void) emittedActiveAudio;
#endif
}

// Main-thread only; audioMutex MUST be unlocked when calling SDL_PauseAudio.
static void audio_syncDevicePause(bool shouldPause) {
    if (!sdlAudioOpened) {
        return;
    }
    if (shouldPause) {
        if (!sdlAudioPaused) {
            SDL_PauseAudio(1);
            sdlAudioPaused = true;
        }
    } else if (sdlAudioPaused) {
        SDL_PauseAudio(0);
        sdlAudioPaused = false;
    }
}

static void audio_closeLocked(void) {
    if (mpgStreamOpen && mpgPoolHandle != NULL) {
        mpg123_close(mpgPoolHandle);
        mpgStreamOpen = false;
    }
    if (mpgFd >= 0) {
        close(mpgFd);
        mpgFd = -1;
    }
    isPlaying = false;
    isPaused = false;
    isFinished = true;
    seekRequested = false;
    seekTarget = 0.0;
    currentPosition = 0.0;
    audio_dsp_resetGain(&audioDsp);
}

static double audio_duration_cache_get(const char *path) {
    uint64_t hash = string_hash(path);
    for (int i = 0; i < AUDIO_DURATION_CACHE_SIZE; ++i) {
        if (audioDurationCache[i].hash == hash) {
            audioDurationCacheEntry entry = audioDurationCache[i];
            if (i > 0) {
                memmove(&audioDurationCache[1], &audioDurationCache[0], (size_t) i * sizeof(audioDurationCache[0]));
                audioDurationCache[0] = entry;
            }
            return entry.duration;
        }
    }
    return -1.0;
}

static void audio_duration_cache_set(const char *path, double duration) {
    if (duration <= 0.0) return;
    uint64_t hash = string_hash(path);
    memmove(&audioDurationCache[1], &audioDurationCache[0], (AUDIO_DURATION_CACHE_SIZE - 1) * sizeof(audioDurationCache[0]));
    audioDurationCache[0].hash = hash;
    audioDurationCache[0].duration = duration;
}

bool audio_isFinished(void) {
    pthread_mutex_lock(&audioMutex);
    bool finished = isFinished;
    pthread_mutex_unlock(&audioMutex);
    return finished;
}

bool audio_isPlaying(void) {
    pthread_mutex_lock(&audioMutex);
    bool playing = isPlaying && !isFinished;
    pthread_mutex_unlock(&audioMutex);
    return playing;
}

bool audio_isPaused(void) {
    pthread_mutex_lock(&audioMutex);
    bool paused = isPaused || audioDsp.fadeAction == AUDIO_DSP_FADE_PAUSE;
    pthread_mutex_unlock(&audioMutex);
    return paused;
}

void audio_pause(void) {
    pthread_mutex_lock(&audioMutex);
    if (isPlaying && !isFinished && !isPaused) {
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, AUDIO_SMOOTH_FADE_MS, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_PAUSE);
        if (r.requestPause) isPaused = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_pauseImmediate(void) {
    pthread_mutex_lock(&audioMutex);
    bool needTail = false;
    if (isPlaying && !isFinished) {
        audio_armDeclickLocked();
        needTail = declickActive;
        isPaused = true;
        audioDsp.gainCurrent = 0.0f;
        audioDsp.gainTarget = 0.0f;
        audioDsp.gainStep = 0.0f;
        audioDsp.fadeAction = AUDIO_DSP_FADE_NONE;
    }
    pthread_mutex_unlock(&audioMutex);
    if (!needTail) {
        audio_syncDevicePause(true);
    }
}

void audio_resume(void) {
    pthread_mutex_lock(&audioMutex);
    bool canPlay = (mpgStreamOpen && !isFinished);
    isPaused = false;
    audioDsp.sleepFadeCompleted = false;
    if (canPlay) {
        audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_NONE);
    }
    pthread_mutex_unlock(&audioMutex);

    if (canPlay) {
        audio_syncDevicePause(false);
    }
}

void audio_startSleepFade(int fadeSeconds) {
    pthread_mutex_lock(&audioMutex);
    if (!isPlaying || isFinished || isPaused || fadeSeconds <= 0) {
        isPaused = true;
        audioDsp.gainCurrent = 0.0f;
        audioDsp.gainTarget = 0.0f;
        audioDsp.gainStep = 0.0f;
        audioDsp.fadeAction = AUDIO_DSP_FADE_NONE;
        audioDsp.sleepFadeCompleted = true;
    } else if (audioDsp.fadeAction != AUDIO_DSP_FADE_SLEEP) {
        audioDsp.sleepFadeCompleted = false;
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, fadeSeconds * 1000, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_SLEEP);
        if (r.requestPause) isPaused = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

bool audio_isSleepFadeActive(void) {
    pthread_mutex_lock(&audioMutex);
    bool active = (audioDsp.fadeAction == AUDIO_DSP_FADE_SLEEP);
    pthread_mutex_unlock(&audioMutex);
    return active;
}

bool audio_isSleepFadeCompleted(void) {
    pthread_mutex_lock(&audioMutex);
    bool completed = audioDsp.sleepFadeCompleted;
    pthread_mutex_unlock(&audioMutex);
    return completed;
}

void audio_cancelSleepFade(void) {
    pthread_mutex_lock(&audioMutex);
    if (audioDsp.fadeAction == AUDIO_DSP_FADE_SLEEP) {
        audioDsp.sleepFadeCompleted = false;
        audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_NONE);
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_setLoudnessBoost(bool enabled) {
    pthread_mutex_lock(&audioMutex);
    audioDsp.loudnessBoostEnabled = enabled;
    pthread_mutex_unlock(&audioMutex);
}

void audio_setAutoLevel(bool enabled) {
    pthread_mutex_lock(&audioMutex);
    audioDsp.autoLevelEnabled = enabled;
    if (!enabled) {
        audioDsp.agcGain = 1.0f;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_setWarmEq(bool enabled) {
    pthread_mutex_lock(&audioMutex);
    audioDsp.warmEqEnabled = enabled;
    if (!enabled) {
        audio_dsp_resetWarmLp(&audioDsp);
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_setEqMeterEnabled(bool enabled) {
    pthread_mutex_lock(&audioMutex);
    audio_dsp_setEqMeterEnabled(&audioDsp, enabled);
    pthread_mutex_unlock(&audioMutex);
}

bool audio_getLiveEqBars(float out[3]) {
    if (out == NULL) return false;
    pthread_mutex_lock(&audioMutex);
    bool active = isPlaying && !isFinished && !isPaused;
    if (active && audioDsp.eqMeterEnabled) {
        out[0] = audioDsp.liveEqBars[0];
        out[1] = audioDsp.liveEqBars[1];
        out[2] = audioDsp.liveEqBars[2];
    } else {
        out[0] = 0.14f;
        out[1] = 0.14f;
        out[2] = 0.14f;
    }
    pthread_mutex_unlock(&audioMutex);
    return active;
}

void audio_startShutdownFade(int durationMs) {
    pthread_mutex_lock(&audioMutex);
    if (isPlaying && !isFinished && !isPaused) {
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, durationMs, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_PAUSE);
        if (r.requestPause) isPaused = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_syncPowerState(void) {
    pthread_mutex_lock(&audioMutex);
    bool shouldPause = !declickActive &&
                       ((!mpgStreamOpen) || isFinished ||
                        (isPaused && audioDsp.fadeAction == AUDIO_DSP_FADE_NONE));
    pthread_mutex_unlock(&audioMutex);
    audio_syncDevicePause(shouldPause);
}

void audio_free_music(void) {
    pthread_mutex_lock(&audioMutex);
    audio_armDeclickLocked();
    bool needTail = declickActive;
    audio_closeLocked();
    musicDuration = 0.0;
    pthread_mutex_unlock(&audioMutex);
    if (!needTail) {
        audio_syncDevicePause(true);
    }
}

double audio_getDuration(void) {
    pthread_mutex_lock(&audioMutex);
    double dur = musicDuration;
    pthread_mutex_unlock(&audioMutex);
    return dur;
}

double audio_getPosition(void) {
    pthread_mutex_lock(&audioMutex);
    double position = seekRequested ? seekTarget : currentPosition;
    pthread_mutex_unlock(&audioMutex);
    return position;
}

void audio_setPosition(double position) {
    pthread_mutex_lock(&audioMutex);
    if (mpgStreamOpen && !isFinished) {
        if (position < 0.0) position = 0.0;
        if (musicDuration > 0.0 && position > musicDuration) position = musicDuration;
        seekTarget = position;
        seekRequested = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_play_path(const char *soundPath, double position, bool askDuration) {
    pthread_mutex_lock(&audioMutex);
    audio_armDeclickLocked();
    audio_closeLocked();
    musicDuration = 0.0;
    if (position < 0.0) position = 0.0;

    bool started = false;
    int fd = open(soundPath, O_RDONLY);
    if (fd >= 0) {
        if (mpgPoolHandle == NULL) {
            mpgPoolHandle = mp3_createDecoderHandle();
        }
        if (mpgPoolHandle != NULL) {
            if (mpg123_open_fd(mpgPoolHandle, fd) == MPG123_OK) {
                mpgStreamOpen = true;
                mpgFd = fd;
                musicDuration = -1.0;
                if (askDuration) {
                    double cachedDuration = audio_duration_cache_get(soundPath);
                    if (cachedDuration >= 0.0) {
                        musicDuration = cachedDuration;
                    } else {
                        musicDuration = mp3_duration_estimate(soundPath);
                        if (musicDuration < 0.0) {
                            double scanCacheDuration = mp3_scanCache_get(soundPath, mpgPoolHandle);
                            if (scanCacheDuration >= 0.0) {
                                musicDuration = scanCacheDuration;
                            } else if (mpg123_scan(mpgPoolHandle) == MPG123_OK) {
                                off_t length = mpg123_length(mpgPoolHandle);
                                if (length > 0) {
                                    double sourceRate = (double) MP3_AUDIO_SAMPLE_RATE;
                                    struct mpg123_frameinfo frameInfo;
                                    if (mpg123_info(mpgPoolHandle, &frameInfo) == MPG123_OK && frameInfo.rate > 0) {
                                        sourceRate = (double) frameInfo.rate;
                                    }
                                    musicDuration = (double) length / sourceRate;
                                }
                                mp3_scanCache_set(soundPath, mpgPoolHandle, musicDuration);
                            }
                        }
                        audio_duration_cache_set(soundPath, musicDuration);
                    }
                }
                if (musicDuration > 0.0 && position > musicDuration) position = musicDuration;
                if (position > 0.0) {
                    if (mpg123_tpf(mpgPoolHandle) <= 0.0) {
                        unsigned char frameBuffer[8192];
                        size_t frameDone = 0;
                        mpg123_decode(mpgPoolHandle, NULL, 0, frameBuffer, sizeof(frameBuffer), &frameDone);
                    }
                    off_t frame = mp3_frameForTime(mpgPoolHandle, position);
                    if (mpg123_seek_frame(mpgPoolHandle, frame, SEEK_SET) >= 0) {
                        currentPosition = position;
                    }
                }
                if (sdlAudioOpened) {
                    isPlaying = true;
                    isPaused = false;
                    isFinished = false;
                    seekRequested = false;
                    audioDsp.gainCurrent = 0.0f;
                    audioDsp.sleepFadeCompleted = false;
                    audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_START_FADE_MS, MP3_AUDIO_SAMPLE_RATE, AUDIO_DSP_FADE_NONE);
                    started = true;
                } else {
                    audio_closeLocked();
                }
            } else {
                fprintf(stderr, "[mp3_reader] mpg123_open_fd failed: %s\n", soundPath);
                hal_writeLog("mp3_reader", "mpg123_open_fd failed");
                close(fd);
            }
        } else {
            fprintf(stderr, "[mp3_reader] mpg123_new failed\n");
            hal_writeLog("mp3_reader", "mpg123_new failed");
            close(fd);
        }
    } else {
        hal_writeLog("mp3_reader", "open failed");
    }
    bool needTail = declickActive;
    pthread_mutex_unlock(&audioMutex);

    if (started) {
        audio_syncDevicePause(false);
    } else if (!needTail) {
        audio_syncDevicePause(true);
    }
}

void audio_play(const char *dir, const char *name, double position, bool askDuration) {
    char soundPath[640];
    snprintf(soundPath, sizeof(soundPath), "%s%s", dir, name);
    audio_play_path(soundPath, position, askDuration);
}

void mp3_reader_init(void) {
    audio_dsp_init(&audioDsp);
    audio_dsp_setSampleRate(&audioDsp, MP3_AUDIO_SAMPLE_RATE);

#ifdef PLATFORM_MIYOOMINI
    audio_ensureMiSysInit();
#endif

    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
            fprintf(stderr, "[mp3_reader] SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s\n", SDL_GetError());
            hal_writeLog("mp3_reader", "SDL_InitSubSystem(SDL_INIT_AUDIO) failed");
        }
    }

    if (mpg123_init() != MPG123_OK) {
        fprintf(stderr, "[mp3_reader] mpg123_init failed\n");
        hal_writeLog("mp3_reader", "mpg123_init failed");
    } else {
        mpgPoolHandle = mp3_createDecoderHandle();
    }

    SDL_AudioSpec want;
    memset(&want, 0, sizeof(want));
    want.freq = MP3_AUDIO_SAMPLE_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = MP3_AUDIO_CHANNELS;
    want.samples = MP3_AUDIO_BUFFER_SAMPLES;
    want.callback = audio_callback;
    want.userdata = NULL;

    if (SDL_OpenAudio(&want, NULL) < 0) {
        fprintf(stderr, "[mp3_reader] SDL_OpenAudio(%dHz %dch %d samples) failed: %s\n",
                MP3_AUDIO_SAMPLE_RATE, MP3_AUDIO_CHANNELS, MP3_AUDIO_BUFFER_SAMPLES, SDL_GetError());
        hal_writeLog("mp3_reader", "SDL_OpenAudio failed");
        sdlAudioOpened = false;
        sdlAudioPaused = true;
    } else {
        sdlAudioOpened = true;
        sdlAudioPaused = true;
        SDL_PauseAudio(1);
#ifdef PLATFORM_MIYOOMINI
        audio_resolveMiAoQueryStat();
#endif
        // MMIYOO_OpenDevice resets MI_AO volume to /appconfigs/system.json "vol" (often MAX on 283!).
        // Only re-apply TelmiOS's active volume here if settings have already been initialized (> 0);
        // at boot, storyTeller.c applies startup volume right after hal_settings_init() while SDL
        // audio is still paused sending zeros, avoiding a redundant MUTE(1)->MUTE(0) boot pop.
        int activeVol = hal_settings_getVolume();
        if (activeVol > 0) {
            hal_settings_setVolume(activeVol, true);
        }
    }
}

void mp3_reader_quit(void) {
    if (sdlAudioOpened) {
        SDL_PauseAudio(1);
        SDL_CloseAudio();
        sdlAudioOpened = false;
        sdlAudioPaused = true;
    }
#ifdef PLATFORM_MIYOOMINI
    miAoQueryChnStatFn = NULL;
#endif
    pthread_mutex_lock(&audioMutex);
    audio_closeLocked();
    lastOutSample[0] = 0;
    lastOutSample[1] = 0;
    declickActive = false;
    declickStart[0] = 0;
    declickStart[1] = 0;
    if (mpgPoolHandle != NULL) {
        mpg123_delete(mpgPoolHandle);
        mpgPoolHandle = NULL;
    }
    pthread_mutex_unlock(&audioMutex);
    mpg123_exit();
}
