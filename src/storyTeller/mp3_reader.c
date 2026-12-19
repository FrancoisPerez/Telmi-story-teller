#include "mp3_reader.h"
#include "audio_dsp.h"
#include "crypt_helpers.h"
#include "hal_hw.h"
#include "hal_paths.h"
#include "time_util.h"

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

#define MP3_DEFAULT_SAMPLE_RATE 44100
#define MP3_DEFAULT_CHANNELS 2
#define AUDIO_SMOOTH_FADE_MS 150
#define AUDIO_IDLE_CLOSE_DELAY_MS 1500UL

#define MP3_CACHE_MAGIC 0x43333350u // "MP3C"
#define MP3_CACHE_VERSION 1
#define MP3_CACHE_HEADER_SIZE (sizeof(uint32_t) + sizeof(int) + sizeof(off_t) + sizeof(double) + sizeof(off_t) + sizeof(size_t))
#define MP3_CACHE_MAX_FILL 200000
#define AUDIO_DURATION_CACHE_SIZE 128

// Exact native sample rates accepted by Miyoo MI_AO_SetPubAttr (verified via libmi_ao.so).
static const long mp3SupportedRates[] = {
    8000L, 11025L, 12000L, 16000L, 22050L, 24000L, 32000L, 44100L, 48000L
};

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
static int activeSampleRate = MP3_DEFAULT_SAMPLE_RATE;
static int activeChannels = MP3_DEFAULT_CHANNELS;
static bool isPlaying = false;
static bool isPaused = false;
static bool isFinished = true;
static bool seekRequested = false;
static double seekTarget = 0.0;
static AudioDspState audioDsp;

// SDL audio hardware device state (main-thread only; never mutated while holding audioMutex).
static bool sdlAudioOpened = false;
static bool sdlAudioPaused = true;
static int sdlOpenedRate = 0;
static int sdlOpenedChannels = 0;
static Uint16 sdlOpenedSamples = 0;
static bool sdlIdleTimerActive = false;
static unsigned long sdlIdleSinceMs = 0;
#ifdef PLATFORM_MIYOOMINI
static bool miSysInitAttempted = false;
#endif

typedef struct {
    uint64_t hash;
    double duration;
} audioDurationCacheEntry;

static audioDurationCacheEntry audioDurationCache[AUDIO_DURATION_CACHE_SIZE];

static bool mp3_isSupportedRate(long rate) {
    for (size_t i = 0; i < sizeof(mp3SupportedRates) / sizeof(mp3SupportedRates[0]); ++i) {
        if (mp3SupportedRates[i] == rate) {
            return true;
        }
    }
    return false;
}

// Largest glitch-free pow2 DMA buffer within MI_AO hardware limits:
//   0 < samples <= freq, samples * channels * 2 <= 51200 B, (1000 * samples) / freq >= 10 ms.
static Uint16 mp3_bufferSamplesForRate(int rate) {
    return (rate >= 22050) ? 8192u : 4096u;
}

static void mp3_configureNativeFormats(mpg123_handle *handle) {
    if (handle == NULL) return;
    mpg123_format_none(handle);
    for (size_t i = 0; i < sizeof(mp3SupportedRates) / sizeof(mp3SupportedRates[0]); ++i) {
        mpg123_format(handle, mp3SupportedRates[i], MPG123_MONO | MPG123_STEREO, MPG123_ENC_SIGNED_16);
    }
}

static void mp3_lockSingleFormat(mpg123_handle *handle, int rate, int channels) {
    if (handle == NULL) return;
    int chFlag = (channels == 1) ? MPG123_MONO : MPG123_STEREO;
    mpg123_format_none(handle);
    mpg123_format(handle, (long) rate, chFlag, MPG123_ENC_SIGNED_16);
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
        mp3_configureNativeFormats(handle);
    }
    return handle;
}

#ifdef PLATFORM_MIYOOMINI
// When SDL_INIT_VIDEO is bypassed (direct /dev/fb0 presenter), libSDL2's fb_init() no longer runs.
// Call MI_SYS_Init() once via SDL_LoadObject before the first SDL_OpenAudio() as a safe fast-boot guard.
static void audio_ensureMiSysInit(void) {
    if (miSysInitAttempted) {
        return;
    }
    miSysInitAttempted = true;
    void *lib = SDL_LoadObject("libmi_sys.so");
    if (lib != NULL) {
        void *sym = SDL_LoadFunction(lib, "MI_SYS_Init");
        if (sym != NULL) {
            int (*miSysInitFn)(void) = NULL;
            memcpy(&miSysInitFn, &sym, sizeof(miSysInitFn));
            (void) miSysInitFn();
        }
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

static void audio_callback(void *userdata, Uint8 *stream, int len) {
    (void) userdata;
    pthread_mutex_lock(&audioMutex);
    if (mpgStreamOpen && mpgPoolHandle != NULL && seekRequested) {
        seekRequested = false;
        off_t frame = mp3_frameForTime(mpgPoolHandle, seekTarget);
        if (mpg123_seek_frame(mpgPoolHandle, frame, SEEK_SET) >= 0) {
            currentPosition = seekTarget;
            if (audioDsp.fadeAction != AUDIO_DSP_FADE_SLEEP) {
                audioDsp.gainCurrent = 0.0f;
                audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, activeSampleRate, AUDIO_DSP_FADE_NONE);
            }
        }
    }
    if (!mpgStreamOpen || mpgPoolHandle == NULL || isPaused || isFinished) {
        memset(stream, 0, (size_t) len);
        pthread_mutex_unlock(&audioMutex);
        return;
    }

    size_t done = 0;
    int result = mpg123_decode(mpgPoolHandle, NULL, 0, stream, (size_t) len, &done);
    if (result == MPG123_NEW_FORMAT && done == 0) {
        result = mpg123_decode(mpgPoolHandle, NULL, 0, stream, (size_t) len, &done);
    }
    if (result == MPG123_OK || result == MPG123_NEW_FORMAT) {
        if (done > 0) {
            AudioDspResult dspRes = audio_dsp_processPcm(&audioDsp, stream, done, len, activeChannels);
            if (dspRes.requestPause) {
                isPaused = true;
            }
            if (done < (size_t) len) {
                memset(stream + done, 0, (size_t) len - done);
            }
            currentPosition += (double) done / (2.0 * (double) activeChannels * (double) activeSampleRate);
        } else {
            memset(stream, 0, (size_t) len);
        }
    } else {
        isFinished = true;
        isPlaying = false;
        if (audioDsp.fadeAction == AUDIO_DSP_FADE_SLEEP) {
            audioDsp.sleepFadeCompleted = true;
            audioDsp.fadeAction = AUDIO_DSP_FADE_NONE;
        }
        memset(stream, 0, (size_t) len);
    }
    pthread_mutex_unlock(&audioMutex);
}

// Main-thread only; audioMutex MUST be unlocked when calling SDL_CloseAudio / SDL_OpenAudio / SDL_PauseAudio.
static void audio_closeDeviceNow(void) {
    if (!sdlAudioOpened) {
        sdlIdleTimerActive = false;
        return;
    }
    if (!sdlAudioPaused) {
        SDL_PauseAudio(1);
        sdlAudioPaused = true;
    }
    SDL_CloseAudio();
    sdlAudioOpened = false;
    sdlAudioPaused = true;
    sdlOpenedRate = 0;
    sdlOpenedChannels = 0;
    sdlOpenedSamples = 0;
    sdlIdleTimerActive = false;
}

static bool audio_openDeviceForFormat(int rate, int channels) {
    Uint16 wantSamples = mp3_bufferSamplesForRate(rate);
    if (sdlAudioOpened &&
        sdlOpenedRate == rate &&
        sdlOpenedChannels == channels &&
        sdlOpenedSamples == wantSamples) {
        return true;
    }

    if (sdlAudioOpened) {
        audio_closeDeviceNow();
    }

#ifdef PLATFORM_MIYOOMINI
    audio_ensureMiSysInit();
#endif

    SDL_AudioSpec want;
    memset(&want, 0, sizeof(want));
    want.freq = rate;
    want.format = AUDIO_S16SYS;
    want.channels = (Uint8) channels;
    want.samples = wantSamples;
    want.callback = audio_callback;
    want.userdata = NULL;

    if (SDL_OpenAudio(&want, NULL) < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "SDL_OpenAudio failed (%dHz %dch %u samples)",
                 rate, channels, (unsigned) wantSamples);
        hal_writeLog("mp3_reader", msg);
        return false;
    }

    sdlAudioOpened = true;
    sdlAudioPaused = true;
    sdlOpenedRate = rate;
    sdlOpenedChannels = channels;
    sdlOpenedSamples = wantSamples;
    sdlIdleTimerActive = false;

    // MMIYOO_OpenDevice resets MI_AO volume to system.json "vol" (often MAX on 283!).
    // Keep device paused and unconditionally re-apply TelmiOS's active validated volume BEFORE unpausing.
    SDL_PauseAudio(1);
    hal_settings_setVolume(hal_settings_getVolume(), true);
    return true;
}

static void audio_syncDevicePause(bool shouldPause) {
    if (shouldPause) {
        if (sdlAudioOpened && !sdlAudioPaused) {
            SDL_PauseAudio(1);
            sdlAudioPaused = true;
            sdlIdleTimerActive = true;
            sdlIdleSinceMs = time_monotonicMs();
        } else if (sdlAudioOpened && sdlAudioPaused && !sdlIdleTimerActive) {
            sdlIdleTimerActive = true;
            sdlIdleSinceMs = time_monotonicMs();
        }
    } else {
        sdlIdleTimerActive = false;
        if (sdlAudioOpened && sdlAudioPaused) {
            SDL_PauseAudio(0);
            sdlAudioPaused = false;
        }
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
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, AUDIO_SMOOTH_FADE_MS, activeSampleRate, AUDIO_DSP_FADE_PAUSE);
        if (r.requestPause) isPaused = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_pauseImmediate(void) {
    pthread_mutex_lock(&audioMutex);
    if (isPlaying && !isFinished) {
        isPaused = true;
        audioDsp.gainCurrent = 0.0f;
        audioDsp.gainTarget = 0.0f;
        audioDsp.gainStep = 0.0f;
        audioDsp.fadeAction = AUDIO_DSP_FADE_NONE;
    }
    pthread_mutex_unlock(&audioMutex);
    audio_syncDevicePause(true);
}

void audio_resume(void) {
    bool needsReopen = !sdlAudioOpened;
    pthread_mutex_lock(&audioMutex);
    bool canPlay = (mpgStreamOpen && !isFinished);
    int rate = activeSampleRate;
    int channels = activeChannels;
    isPaused = false;
    audioDsp.sleepFadeCompleted = false;
    if (canPlay) {
        if (needsReopen) {
            audioDsp.gainCurrent = 0.0f;
        }
        audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, rate, AUDIO_DSP_FADE_NONE);
    }
    pthread_mutex_unlock(&audioMutex);

    if (canPlay) {
        if (audio_openDeviceForFormat(rate, channels)) {
            audio_syncDevicePause(false);
        } else {
            pthread_mutex_lock(&audioMutex);
            isPaused = true;
            pthread_mutex_unlock(&audioMutex);
        }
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
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, fadeSeconds * 1000, activeSampleRate, AUDIO_DSP_FADE_SLEEP);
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
        audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, activeSampleRate, AUDIO_DSP_FADE_NONE);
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
        AudioDspResult r = audio_dsp_setRamp(&audioDsp, 0.0f, durationMs, activeSampleRate, AUDIO_DSP_FADE_PAUSE);
        if (r.requestPause) isPaused = true;
    }
    pthread_mutex_unlock(&audioMutex);
}

void audio_syncPowerState(void) {
    pthread_mutex_lock(&audioMutex);
    bool shouldPause = (!mpgStreamOpen) || isFinished ||
                       (isPaused && audioDsp.fadeAction == AUDIO_DSP_FADE_NONE);
    pthread_mutex_unlock(&audioMutex);

    audio_syncDevicePause(shouldPause);

    if (shouldPause && sdlAudioOpened && sdlAudioPaused && sdlIdleTimerActive) {
        unsigned long elapsed = time_monotonicMs() - sdlIdleSinceMs;
        if (elapsed >= AUDIO_IDLE_CLOSE_DELAY_MS) {
            audio_closeDeviceNow();
        }
    }
}

void audio_free_music(void) {
    pthread_mutex_lock(&audioMutex);
    audio_closeLocked();
    musicDuration = 0.0;
    pthread_mutex_unlock(&audioMutex);
    audio_syncDevicePause(true);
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

// Re-open the already-open stream fd locked to 44100 Hz stereo fallback (called with audioMutex held).
static bool audio_reopenFallbackLocked(double seekPos) {
    if (!mpgStreamOpen || mpgPoolHandle == NULL || mpgFd < 0) {
        return false;
    }
    mpg123_close(mpgPoolHandle);
    mpgStreamOpen = false;
    if (lseek(mpgFd, 0, SEEK_SET) < 0) {
        return false;
    }
    mp3_lockSingleFormat(mpgPoolHandle, MP3_DEFAULT_SAMPLE_RATE, MP3_DEFAULT_CHANNELS);
    if (mpg123_open_fd(mpgPoolHandle, mpgFd) != MPG123_OK) {
        return false;
    }
    mpgStreamOpen = true;
    activeSampleRate = MP3_DEFAULT_SAMPLE_RATE;
    activeChannels = MP3_DEFAULT_CHANNELS;
    audio_dsp_setSampleRate(&audioDsp, activeSampleRate);
    currentPosition = 0.0;
    if (seekPos > 0.0) {
        long rate = 0;
        int ch = 0, enc = 0;
        (void) mpg123_getformat(mpgPoolHandle, &rate, &ch, &enc);
        if (mpg123_tpf(mpgPoolHandle) <= 0.0) {
            unsigned char frameBuffer[8192];
            size_t frameDone = 0;
            mpg123_decode(mpgPoolHandle, NULL, 0, frameBuffer, sizeof(frameBuffer), &frameDone);
        }
        off_t frame = mp3_frameForTime(mpgPoolHandle, seekPos);
        if (mpg123_seek_frame(mpgPoolHandle, frame, SEEK_SET) >= 0) {
            currentPosition = seekPos;
        }
    }
    audioDsp.gainCurrent = 0.0f;
    audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, activeSampleRate, AUDIO_DSP_FADE_NONE);
    return true;
}

void audio_play_path(const char *soundPath, double position, bool askDuration) {
    // Pause callback before swapping stream/format (never hold audioMutex across SDL_*Audio).
    audio_syncDevicePause(true);

    pthread_mutex_lock(&audioMutex);
    audio_closeLocked();
    musicDuration = 0.0;
    if (position < 0.0) position = 0.0;

    bool started = false;
    int targetRate = MP3_DEFAULT_SAMPLE_RATE;
    int targetChannels = MP3_DEFAULT_CHANNELS;
    double resolvedPos = 0.0;

    int fd = open(soundPath, O_RDONLY);
    if (fd >= 0) {
        if (mpgPoolHandle == NULL) {
            mpgPoolHandle = mp3_createDecoderHandle();
        } else {
            mp3_configureNativeFormats(mpgPoolHandle);
        }
        if (mpgPoolHandle != NULL) {
            if (mpg123_open_fd(mpgPoolHandle, fd) == MPG123_OK) {
                mpgStreamOpen = true;
                mpgFd = fd;

                long fmtRate = 0;
                int fmtChannels = 0;
                int fmtEncoding = 0;
                if (mpg123_getformat(mpgPoolHandle, &fmtRate, &fmtChannels, &fmtEncoding) == MPG123_OK &&
                    mp3_isSupportedRate(fmtRate) &&
                    (fmtChannels == 1 || fmtChannels == 2) &&
                    fmtEncoding == MPG123_ENC_SIGNED_16) {
                    targetRate = (int) fmtRate;
                    targetChannels = fmtChannels;
                    // Lock handle to detected native format so mid-stream glitches cannot shift format.
                    mp3_lockSingleFormat(mpgPoolHandle, targetRate, targetChannels);
                } else {
                    // Unsupported rate/channel count -> cleanly fall back to 44100 Hz stereo.
                    mpg123_close(mpgPoolHandle);
                    mpgStreamOpen = false;
                    if (lseek(fd, 0, SEEK_SET) >= 0) {
                        mp3_lockSingleFormat(mpgPoolHandle, MP3_DEFAULT_SAMPLE_RATE, MP3_DEFAULT_CHANNELS);
                        if (mpg123_open_fd(mpgPoolHandle, fd) == MPG123_OK) {
                            mpgStreamOpen = true;
                            targetRate = MP3_DEFAULT_SAMPLE_RATE;
                            targetChannels = MP3_DEFAULT_CHANNELS;
                        }
                    }
                }

                if (mpgStreamOpen) {
                    activeSampleRate = targetRate;
                    activeChannels = targetChannels;
                    audio_dsp_setSampleRate(&audioDsp, activeSampleRate);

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
                                        double sourceRate = (double) activeSampleRate;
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
                    resolvedPos = currentPosition;
                    isPlaying = true;
                    isPaused = false;
                    isFinished = false;
                    seekRequested = false;
                    audioDsp.gainCurrent = 0.0f;
                    audioDsp.sleepFadeCompleted = false;
                    audio_dsp_setRamp(&audioDsp, 1.0f, AUDIO_SMOOTH_FADE_MS, activeSampleRate, AUDIO_DSP_FADE_NONE);
                    started = true;
                } else {
                    hal_writeLog("mp3_reader", "mpg123 fallback open failed");
                    audio_closeLocked();
                }
            } else {
                hal_writeLog("mp3_reader", "mpg123_open_fd failed");
                close(fd);
            }
        } else {
            hal_writeLog("mp3_reader", "mpg123_new failed");
            close(fd);
        }
    } else {
        hal_writeLog("mp3_reader", "open failed");
    }
    pthread_mutex_unlock(&audioMutex);

    if (started) {
        bool deviceReady = audio_openDeviceForFormat(targetRate, targetChannels);
        if (!deviceReady &&
            (targetRate != MP3_DEFAULT_SAMPLE_RATE || targetChannels != MP3_DEFAULT_CHANNELS)) {
            pthread_mutex_lock(&audioMutex);
            bool fallbackOk = audio_reopenFallbackLocked(resolvedPos);
            pthread_mutex_unlock(&audioMutex);
            if (fallbackOk) {
                deviceReady = audio_openDeviceForFormat(MP3_DEFAULT_SAMPLE_RATE, MP3_DEFAULT_CHANNELS);
            }
        }
        if (deviceReady) {
            audio_syncDevicePause(false);
        } else {
            pthread_mutex_lock(&audioMutex);
            audio_closeLocked();
            pthread_mutex_unlock(&audioMutex);
            audio_syncDevicePause(true);
        }
    } else {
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
    activeSampleRate = MP3_DEFAULT_SAMPLE_RATE;
    activeChannels = MP3_DEFAULT_CHANNELS;
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        SDL_InitSubSystem(SDL_INIT_AUDIO);
    }
    if (mpg123_init() != MPG123_OK) {
        hal_writeLog("mp3_reader", "mpg123_init failed");
    } else {
        mpgPoolHandle = mp3_createDecoderHandle();
    }
    // Leave SDL audio hardware closed until playback actually starts (0 wakeups/s + DAC off on menu!).
    sdlAudioOpened = false;
    sdlAudioPaused = true;
    sdlOpenedRate = 0;
    sdlOpenedChannels = 0;
    sdlOpenedSamples = 0;
    sdlIdleTimerActive = false;
}

void mp3_reader_quit(void) {
    audio_closeDeviceNow();
    pthread_mutex_lock(&audioMutex);
    audio_closeLocked();
    if (mpgPoolHandle != NULL) {
        mpg123_delete(mpgPoolHandle);
        mpgPoolHandle = NULL;
    }
    pthread_mutex_unlock(&audioMutex);
    mpg123_exit();
}
