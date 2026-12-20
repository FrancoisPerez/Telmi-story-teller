#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_parameters.h"
#include "atomic_file.h"
#include "audio_dsp.h"
#include "battery_guard.h"
#include "hal_paths.h"
#include "miyoo_fb.h"
#include "music_meta.h"
#include "nodes_index.h"
#include "power_telemetry.h"
#include "recent_store.h"
#include "thumb_cache.h"
#include "time_util.h"
#include "ui_anim.h"
#include "cjson/cJSON.h"
#include "system/system.h"

#define BATMON_CURVE_ONLY
#include "../../src/batmon/batmon.h"
#undef BATMON_CURVE_ONLY

static const char *test_tmpDir(void) {
    const char *env = getenv("TMPDIR");
    return (env != NULL && env[0] != '\0') ? env : "/tmp";
}

static void test_hal_paths(void) {
    char out[256];
    hal_setRootPathOverride("/tmp/telmi_sim_root/");
    hal_path(out, sizeof(out), "Stories/PackA");
    assert(strcmp(out, "/tmp/telmi_sim_root/Stories/PackA") == 0);
    hal_path(out, sizeof(out), "/Saves/.parameters");
    assert(strcmp(out, "/tmp/telmi_sim_root/Saves/.parameters") == 0);
    hal_setRootPathOverride(NULL);
}

static void test_time_util(void) {
    time_resetForTest();
    time_setMockMonotonicMs(1000, true);
    assert(time_wait());
    time_setMockMonotonicMs(1030, true);
    assert(!time_wait());
    time_setMockMonotonicMs(1060, true);
    assert(time_wait());

    // Adaptive seek escalation: 10, 10, 30, 30, 30, 60
    time_resetForTest();
    time_setMockMonotonicMs(5000, true); assert(time_adaptiveSeekStep(1) == 10);
    time_setMockMonotonicMs(5300, true); assert(time_adaptiveSeekStep(1) == 10);
    time_setMockMonotonicMs(5600, true); assert(time_adaptiveSeekStep(1) == 30);
    time_setMockMonotonicMs(5900, true); assert(time_adaptiveSeekStep(1) == 30);
    time_setMockMonotonicMs(6200, true); assert(time_adaptiveSeekStep(1) == 30);
    time_setMockMonotonicMs(6500, true); assert(time_adaptiveSeekStep(1) == 60);
    // Reverse direction resets immediately
    time_setMockMonotonicMs(6800, true); assert(time_adaptiveSeekStep(-1) == -10);
    // Idle >2s resets
    time_setMockMonotonicMs(9500, true); assert(time_adaptiveSeekStep(-1) == -10);
    time_resetForTest();
}

static void test_audio_dsp(void) {
    AudioDspState dsp;
    audio_dsp_init(&dsp);

    // 1. Soft limiter C1 boost & non-clipping
    assert(audio_dsp_softLimitSample(0, 1.0f) == 0);
    int16_t boosted = audio_dsp_softLimitSample(10000, 1.0f);
    assert(boosted >= 15490 && boosted <= 15510);
    assert(audio_dsp_softLimitSample(-10000, 1.0f) == -boosted);
    assert(audio_dsp_softLimitSample(32767, 1.0f) < 32767);
    assert(audio_dsp_softLimitSample(-32768, 1.0f) > -32767);
    assert(audio_dsp_softLimitSample(32767, 0.0f) == 0);

    // 2. Pause fade completes and zero-fills remainder
    audio_dsp_setRamp(&dsp, 0.0f, 10, 1000, AUDIO_DSP_FADE_PAUSE); // 10 frames
    int16_t buf[40]; // 20 stereo frames
    for (int i = 0; i < 40; ++i) buf[i] = 20000;
    AudioDspResult r = audio_dsp_processPcm(&dsp, (uint8_t *) buf, sizeof(buf), (int) sizeof(buf), 2);
    assert(r.requestPause);
    assert(!r.sleepCompleted);
    assert(buf[38] == 0 && buf[39] == 0);

    // 3. Sleep fade completes and flags sleepCompleted
    audio_dsp_resetGain(&dsp);
    audio_dsp_setRamp(&dsp, 0.0f, 5, 1000, AUDIO_DSP_FADE_SLEEP);
    for (int i = 0; i < 40; ++i) buf[i] = 15000;
    r = audio_dsp_processPcm(&dsp, (uint8_t *) buf, sizeof(buf), (int) sizeof(buf), 2);
    assert(r.requestPause && r.sleepCompleted && dsp.sleepFadeCompleted);

    // 4. Silence-gated RMS auto-leveler boosts quiet speech, ducks loud speech, freezes on silence
    audio_dsp_init(&dsp);
    dsp.autoLevelEnabled = true;
    int16_t pcm[256]; // 128 stereo frames
    // Quiet speech (~0.05 RMS, well above noise gate 0.015) -> agcGain rises above 1.0
    for (int b = 0; b < 8; ++b) {
        for (int i = 0; i < 256; ++i) pcm[i] = 1600;
        audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    }
    assert(dsp.agcGain > 1.25f && dsp.agcGain <= 2.01f);
    float gainBeforeSilence = dsp.agcGain;
    // Near-silence hiss (~0.003 RMS, below 0.015 gate) -> agcGain MUST NOT pump!
    for (int b = 0; b < 8; ++b) {
        for (int i = 0; i < 256; ++i) pcm[i] = 90;
        audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    }
    assert(fabsf(dsp.agcGain - gainBeforeSilence) < 0.0001f);
    // Loud track (~0.60 RMS) -> agcGain gently ducks below 1.0
    for (int b = 0; b < 12; ++b) {
        for (int i = 0; i < 256; ++i) pcm[i] = 20000;
        audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    }
    assert(dsp.agcGain < 0.85f && dsp.agcGain >= 0.64f);

    // 5. Warm Night Mode low-pass EQ attenuates harsh high-frequency Nyquist alternating tone
    audio_dsp_init(&dsp);
    dsp.autoLevelEnabled = false;
    dsp.warmEqEnabled = true;
    for (int i = 0; i < 128; ++i) {
        int16_t v = (i & 1) ? 16000 : -16000;
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    assert(abs(pcm[200]) < 8000); // attenuated strongly vs 16000 input!

    // 6. Live 3-band voice-reactive equalizer responds strongly to speech vs silence
    audio_dsp_init(&dsp);
    dsp.autoLevelEnabled = false;
    for (int i = 0; i < 128; ++i) {
        int16_t v = (int16_t) (18000.0 * sin((double) i * 0.35));
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    assert(dsp.liveEqBars[0] > 0.35f || dsp.liveEqBars[1] > 0.35f);
    assert(dsp.liveEqBars[0] <= 1.0f && dsp.liveEqBars[1] <= 1.0f && dsp.liveEqBars[2] <= 1.0f);

    // 7. EQ meter bypass when screen OFF skips 3-band crossover updates completely
    audio_dsp_init(&dsp);
    dsp.autoLevelEnabled = false;
    audio_dsp_setEqMeterEnabled(&dsp, false);
    assert(!dsp.eqMeterEnabled);
    for (int i = 0; i < 128; ++i) {
        int16_t v = (int16_t) (20000.0 * sin((double) i * 0.35));
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    assert(dsp.liveEqBars[0] == 0.15f && dsp.liveEqBars[1] == 0.15f && dsp.liveEqBars[2] == 0.15f);
    assert(dsp.eqLowStateQ4 == 0 && dsp.eqMidStateQ4 == 0);
    audio_dsp_setEqMeterEnabled(&dsp, true);
    assert(dsp.eqMeterEnabled);
    audio_dsp_processPcm(&dsp, (uint8_t *) pcm, sizeof(pcm), (int) sizeof(pcm), 2);
    assert(dsp.liveEqBars[0] > 0.35f || dsp.liveEqBars[1] > 0.35f);

    // 8. Mono (channels == 1) processing: boost, AGC, warm LP, and pause fade
    audio_dsp_init(&dsp);
    dsp.autoLevelEnabled = true;
    int16_t monoBuf[128];
    for (int b = 0; b < 8; ++b) {
        for (int i = 0; i < 128; ++i) monoBuf[i] = 1600;
        audio_dsp_processPcm(&dsp, (uint8_t *) monoBuf, sizeof(monoBuf), (int) sizeof(monoBuf), 1);
    }
    assert(dsp.agcGain > 1.25f && dsp.agcGain <= 2.01f);
    audio_dsp_setRamp(&dsp, 0.0f, 10, 1000, AUDIO_DSP_FADE_PAUSE); // 10 mono frames
    for (int i = 0; i < 128; ++i) monoBuf[i] = 16000;
    r = audio_dsp_processPcm(&dsp, (uint8_t *) monoBuf, sizeof(monoBuf), (int) sizeof(monoBuf), 1);
    assert(r.requestPause && monoBuf[127] == 0);

    // 9. Night Mode warm LP across 22050 Hz and 44100 Hz sample rates
    const int rates[2] = {22050, 44100};
    for (int ri = 0; ri < 2; ++ri) {
        audio_dsp_init(&dsp);
        audio_dsp_setSampleRate(&dsp, rates[ri]);
        assert(dsp.sampleRate == rates[ri]);
        dsp.autoLevelEnabled = false;
        dsp.warmEqEnabled = true;
        for (int i = 0; i < 128; ++i) {
            int16_t v = (i & 1) ? 16000 : -16000;
            monoBuf[i] = v;
        }
        audio_dsp_processPcm(&dsp, (uint8_t *) monoBuf, sizeof(monoBuf), (int) sizeof(monoBuf), 1);
        assert(abs(monoBuf[120]) < 12000); // Nyquist tone strongly attenuated at both rates
    }

    // 10. Extreme INT16_MIN (-32768) / INT16_MAX (+32767) overflow safety (mono & stereo)
    assert(audio_dsp_softLimitGain(-32768, 2.0f) < 0);
    assert(audio_dsp_softLimitGain(32767, 2.0f) > 0);
    for (int ch = 1; ch <= 2; ++ch) {
        audio_dsp_init(&dsp);
        dsp.loudnessBoostEnabled = true;
        dsp.autoLevelEnabled = true;
        dsp.warmEqEnabled = true;
        audio_dsp_setEqMeterEnabled(&dsp, true);

        int16_t extNeg[256];
        int16_t extPos[256];
        int16_t extAlt[256];
        for (int i = 0; i < 256; ++i) {
            extNeg[i] = -32768;
            extPos[i] = 32767;
            extAlt[i] = (i & 1) ? 32767 : -32768;
        }
        audio_dsp_processPcm(&dsp, (uint8_t *) extNeg, sizeof(extNeg), (int) sizeof(extNeg), ch);
        assert(extNeg[200] < 0); // no signed overflow wrap to positive!
        audio_dsp_resetWarmLp(&dsp);
        audio_dsp_processPcm(&dsp, (uint8_t *) extPos, sizeof(extPos), (int) sizeof(extPos), ch);
        assert(extPos[200] > 0); // no signed overflow wrap to negative!
        audio_dsp_processPcm(&dsp, (uint8_t *) extAlt, sizeof(extAlt), (int) sizeof(extAlt), ch);
        assert(dsp.liveEqBars[0] >= 0.0f && dsp.liveEqBars[0] <= 1.0f);
        assert(dsp.liveEqBars[1] >= 0.0f && dsp.liveEqBars[1] <= 1.0f);
        assert(dsp.liveEqBars[2] >= 0.0f && dsp.liveEqBars[2] <= 1.0f);
    }
}

static void test_atomic_file(void) {
    char path[512], tmpPath[540];
    snprintf(path, sizeof(path), "%s/telmi_unit_atomic.json", test_tmpDir());
    snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", path);
    remove(path);
    remove(tmpPath);

    assert(atomic_write_text(path, "{\"version\":1}"));
    assert(access(tmpPath, F_OK) != 0); // no stray .tmp left behind!

    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    char buf[64] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    assert(n == 13 && strcmp(buf, "{\"version\":1}") == 0);

    // Atomic overwrite replaces cleanly
    assert(atomic_write_text(path, "{\"version\":2,\"ok\":true}"));
    fp = fopen(path, "rb");
    assert(fp != NULL);
    memset(buf, 0, sizeof(buf));
    n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    assert(strcmp(buf, "{\"version\":2,\"ok\":true}") == 0);

    // Invalid directory fails cleanly without crashing
    assert(!atomic_write_text("/nonexistent_dir_telmi_xyz/file.json", "abc"));
    remove(path);
}

static void test_nodes_index(void) {
    const char *sampleJson =
        "{"
        "  \"stages\": {"
        "    \"st_z\": {\"audio\": \"z.mp3\"},"
        "    \"st_a\": {\"audio\": \"a.mp3\"},"
        "    \"st_m\": {\"audio\": \"m.mp3\"}"
        "  },"
        "  \"actions\": {"
        "    \"act_2\": [{\"stage\": \"st_z\"}],"
        "    \"act_1\": [{\"stage\": \"st_a\"}]"
        "  }"
        "}";
    cJSON *root = cJSON_Parse(sampleJson);
    assert(root != NULL);

    StoryNodeIndex idx;
    nodes_index_init(&idx);
    nodes_index_build(&idx, root);
    assert(idx.stageCount == 3);
    assert(idx.actionCount == 2);

    cJSON *stA = nodes_index_findStage(&idx, "st_a");
    assert(stA != NULL && strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(stA, "audio")), "a.mp3") == 0);
    cJSON *stZ = nodes_index_findStage(&idx, "st_z");
    assert(stZ != NULL && strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(stZ, "audio")), "z.mp3") == 0);
    assert(nodes_index_findStage(&idx, "missing") == NULL);

    cJSON *act1 = nodes_index_findAction(&idx, "act_1");
    assert(act1 != NULL && cJSON_IsArray(act1));
    assert(nodes_index_findAction(&idx, "act_99") == NULL);

    nodes_index_clear(&idx);
    cJSON_Delete(root);
}

static void test_thumb_cache(void) {
    char tmpDir[512], srcFile[512], orphanSrc[512], strayTmp[560];
    snprintf(tmpDir, sizeof(tmpDir), "%s/telmi_unit_thumbs", test_tmpDir());
    snprintf(srcFile, sizeof(srcFile), "%s/telmi_unit_src_cover.png", test_tmpDir());
    snprintf(orphanSrc, sizeof(orphanSrc), "%s/telmi_unit_orphan_cover.png", test_tmpDir());
    FILE *fp = fopen(srcFile, "wb");
    assert(fp != NULL);
    const char *dummy = "DUMMY_PNG_CONTENT_FOR_STAT";
    fwrite(dummy, 1, strlen(dummy), fp);
    fclose(fp);

    // Downscale 8x8 solid opaque -> 4x4 RGB565
    uint32_t src[64];
    for (int i = 0; i < 64; ++i) src[i] = 0xFFFF8000u; // opaque orange
    uint32_t dst[16];
    assert(thumb_downscaleArgb(src, 8, 8, 8, 4, 4, dst));
    for (int i = 0; i < 16; ++i) assert(dst[i] == 0xFFFF8000u);

    // Verify exact RGB565 packing (R=255->31, G=128->32, B=0->0 => 0xFC00)
    uint16_t packed565[16];
    thumb_argbToRgb565(dst, packed565, 16);
    for (int i = 0; i < 16; ++i) assert(packed565[i] == 0xFC00u);

    assert(thumb_cache_saveArgb(tmpDir, srcFile, 4, dst, 4, 4));
    assert(thumb_cache_hasValid(tmpDir, srcFile, 4));

    ThumbImage loaded;
    assert(thumb_cache_load(tmpDir, srcFile, 4, &loaded));
    assert(loaded.width == 4 && loaded.height == 4 && loaded.pixfmt == THUMB_FMT_RGB565);
    assert(loaded.byteSize == 4 * 4 * 2);
    thumb_image_free(&loaded);

    // Modify source file size -> cache MUST invalidate!
    fp = fopen(srcFile, "wb");
    assert(fp != NULL);
    fwrite("LONGER_MODIFIED_CONTENT_1234567890", 1, 34, fp);
    fclose(fp);
    assert(!thumb_cache_hasValid(tmpDir, srcFile, 4));
    assert(!thumb_cache_load(tmpDir, srcFile, 4, &loaded));

    // Save translucent image -> stored as ARGB8888
    dst[0] = 0x80FF8000u;
    assert(thumb_cache_saveArgb(tmpDir, srcFile, 4, dst, 4, 4));
    assert(thumb_cache_load(tmpDir, srcFile, 4, &loaded));
    assert(loaded.pixfmt == THUMB_FMT_ARGB8888 && loaded.byteSize == 4 * 4 * 4);
    thumb_image_free(&loaded);

    // Self-cleaning cache: save second thumb + stray .tmp, delete orphan source -> prune removes ONLY orphan + .tmp!
    fp = fopen(orphanSrc, "wb");
    assert(fp != NULL);
    fwrite("ORPHAN_COVER_DATA", 1, 17, fp);
    fclose(fp);
    assert(thumb_cache_saveArgb(tmpDir, orphanSrc, 4, dst, 4, 4));
    snprintf(strayTmp, sizeof(strayTmp), "%s/stale_partial.tmp", tmpDir);
    fp = fopen(strayTmp, "wb");
    assert(fp != NULL);
    fwrite("partial", 1, 7, fp);
    fclose(fp);

    remove(orphanSrc);
    int pruned = thumb_cache_pruneOrphans(tmpDir);
    assert(pruned >= 2);
    assert(thumb_cache_hasValid(tmpDir, srcFile, 4)); // live cover kept!
    assert(access(strayTmp, F_OK) != 0);              // stray .tmp deleted!

    remove(srcFile);
    thumb_cache_pruneOrphans(tmpDir);
}

static void test_music_meta(void) {
    assert(!music_meta_isMp3File(""));
    assert(!music_meta_isMp3File("a"));
    assert(!music_meta_isMp3File(".."));
    assert(music_meta_isMp3File("Track.MP3"));

    char last[128] = "";
    assert(music_meta_isNewAlbum("plain.mp3", last, sizeof(last)));
    assert(!music_meta_isNewAlbum("plain2.mp3", last, sizeof(last)));
    assert(music_meta_isNewAlbum("Artist_Album_01_Title.mp3", last, sizeof(last)));

    char t[128], a[128], img[128];
    music_meta_parseTrack("Aldebert_Enfantillages_01_SuperMamie.mp3", t, sizeof(t), a, sizeof(a), img, sizeof(img));
    assert(strcmp(t, "01. SuperMamie") == 0);
    assert(strcmp(a, "Aldebert - Enfantillages") == 0);

    music_meta_parseTrack("Henri Des - La petite Charlotte.mp3", t, sizeof(t), a, sizeof(a), img, sizeof(img));
    assert(strcmp(t, "La petite Charlotte") == 0);
    assert(strcmp(a, "Henri Des") == 0);

    music_meta_parseTrack("SoloTrack.mp3", t, sizeof(t), a, sizeof(a), img, sizeof(img));
    assert(strcmp(t, "SoloTrack") == 0 && strcmp(a, "") == 0);
}

static void test_battery_guard(void) {
    BatteryGuard g;
    battery_guard_init(&g);
    assert(!battery_guard_step(&g, 100, true, 1, 3));  // arms startTime
    assert(!battery_guard_step(&g, 120, true, 1, 3));  // <30s grace
    assert(!battery_guard_step(&g, 140, true, 500, 3)); // charging
    assert(!battery_guard_step(&g, 155, false, 0, 3)); // missing sensor
    assert(!battery_guard_step(&g, 170, true, 2, 3));  // low #1
    assert(!battery_guard_step(&g, 180, true, 2, 3));  // low #2
    assert(battery_guard_step(&g, 190, true, 2, 3));   // low #3 -> shutdown!

    char lbl[8];
    int pct = 0;
    bool chg = false;
    battery_formatLabel(500, lbl, sizeof(lbl), &pct, &chg);
    assert(chg && strcmp(lbl, "CHG") == 0);
    battery_formatLabel(42, lbl, sizeof(lbl), &pct, &chg);
    assert(!chg && pct == 42 && strcmp(lbl, "42%") == 0);
}

static void test_parameters(void) {
    char pFile[512];
    snprintf(pFile, sizeof(pFile), "%s/telmi_unit_params.json", test_tmpDir());
    FILE *fp = fopen(pFile, "w");
    assert(fp != NULL);
    fprintf(fp,
        "{"
        "\"audioVolumeMax\": 0.6,"
        "\"audioVolumeMaxNightMode\": 0.4,"
        "\"audioVolumeMaxHeadphones\": 0.32,"
        "\"storySleepTimerMinutes\": 25,"
        "\"storyResumeRewindSeconds\": 99,"
        "\"lowBatteryShutdownPercent\": -5,"
        "\"audioLoudnessBoost\": true,"
        "\"audioAutoLevel\": false,"
        "\"nightModeWarmAudio\": false,"
        "\"nightModeRememberPlaylist\": true,"
        "\"hapticFeedback\": false,"
        "\"uiAnimations\": false"
        "}"
    );
    fclose(fp);

    parameters_resetDefaults();
    assert(parameters_getUiAnimations());
    assert(parameters_getAudioAutoLevel());
    assert(parameters_getNightModeWarmAudio());
    parameters_initFromPath(pFile);
    assert(parameters_getAudioVolumeMax() == 15);
    parameters_setNightModeActive(true);
    assert(parameters_getAudioVolumeMax() == 10);
    parameters_setHeadphoneConnected(true);
    assert(parameters_getAudioVolumeMax() == 8); // strictest cap wins!
    assert(parameters_getStorySleepTimerMinutes() == 25);
    assert(parameters_getStoryResumeRewindSeconds() == 60); // clamped
    assert(parameters_getLowBatteryShutdownPercent() == 0); // clamped
    assert(parameters_getAudioLoudnessBoost());
    assert(!parameters_getAudioAutoLevel());
    assert(!parameters_getNightModeWarmAudio());
    assert(parameters_getNightModeRememberPlaylist());
    assert(!parameters_getHapticFeedback());
    assert(parameters_getHapticMode() == HAPTIC_OFF);
    assert(!parameters_getUiAnimations());
    remove(pFile);

    // Wave 4: HapticMode default HAPTIC_CONFIRM_ONLY, backwards-compat bool/str/int parsing,
    // audioAutoPlayLimit default 2 & setter, runtime setters & atomic parameters_saveToPath()
    parameters_resetDefaults();
    assert(parameters_getHapticMode() == HAPTIC_CONFIRM_ONLY);
    assert(parameters_getHapticFeedback());
    assert(parameters_getAutoPlayLimit() == 2);
    assert(parameters_getLanguage() == UI_LANG_FR);

    // Language parsing: default FR when absent, case-insensitive "en"/"EN" and "fr"/"FR"
    const struct {
        const char *json;
        UiLanguage expectedLang;
    } langCases[] = {
        {"{}", UI_LANG_FR},
        {"{\"language\": \"en\"}", UI_LANG_EN},
        {"{\"language\": \"EN\"}", UI_LANG_EN},
        {"{\"language\": \"fr\"}", UI_LANG_FR},
        {"{\"language\": \"FR\"}", UI_LANG_FR},
        {"{\"language\": \"de\"}", UI_LANG_FR},
    };
    for (size_t i = 0; i < sizeof(langCases) / sizeof(langCases[0]); ++i) {
        fp = fopen(pFile, "w");
        assert(fp != NULL);
        fputs(langCases[i].json, fp);
        fclose(fp);

        parameters_resetDefaults();
        parameters_initFromPath(pFile);
        assert(parameters_getLanguage() == langCases[i].expectedLang);
    }

    const struct {
        const char *jsonVal;
        HapticMode expectedMode;
        bool expectedBool;
    } hapticCases[] = {
        {"false", HAPTIC_OFF, false},
        {"true", HAPTIC_FULL, true},
        {"\"off\"", HAPTIC_OFF, false},
        {"\"confirm\"", HAPTIC_CONFIRM_ONLY, true},
        {"\"full\"", HAPTIC_FULL, true},
        {"0", HAPTIC_OFF, false},
        {"1", HAPTIC_CONFIRM_ONLY, true},
        {"2", HAPTIC_FULL, true},
    };
    for (size_t i = 0; i < sizeof(hapticCases) / sizeof(hapticCases[0]); ++i) {
        fp = fopen(pFile, "w");
        assert(fp != NULL);
        fprintf(fp, "{\"hapticFeedback\": %s, \"unknownUserField\": 1234}", hapticCases[i].jsonVal);
        fclose(fp);

        parameters_resetDefaults();
        parameters_initFromPath(pFile);
        assert(parameters_getHapticMode() == hapticCases[i].expectedMode);
        assert(parameters_getHapticFeedback() == hapticCases[i].expectedBool);
    }

    parameters_setAudioVolumeMax(0.4);
    parameters_setAudioVolumeStartup(0.9); // clamped to <= max
    assert(parameters_getAudioVolumeMax() == 10);
    assert(parameters_getAudioVolumeStartup() == 10);
    parameters_setAudioVolumeStartup(0.01); // clamped to 0.05 -> 1
    assert(parameters_getAudioVolumeStartup() == 1);
    parameters_setAudioAutoLevel(false);
    parameters_setNightModeWarmAudio(false);
    parameters_setScreenOnInactivityTime(90);
    parameters_setScreenOffInactivityTime(240);
    parameters_setHapticMode(HAPTIC_OFF);
    parameters_setAutoPlayLimit(-1);
    parameters_setLanguage(UI_LANG_EN);
    assert(parameters_saveToPath(pFile));

    parameters_resetDefaults();
    assert(parameters_getLanguage() == UI_LANG_FR);
    parameters_initFromPath(pFile);
    assert(parameters_getAudioVolumeMax() == 10);
    assert(parameters_getAudioVolumeStartup() == 1);
    assert(!parameters_getAudioAutoLevel());
    assert(!parameters_getNightModeWarmAudio());
    assert(parameters_getScreenOnInactivityTime() == 90);
    assert(parameters_getScreenOffInactivityTime() == 240);
    assert(parameters_getHapticMode() == HAPTIC_OFF);
    assert(parameters_getAutoPlayLimit() == -1);
    assert(parameters_getLanguage() == UI_LANG_EN);

    fp = fopen(pFile, "r");
    assert(fp != NULL);
    char savedJson[2048] = {0};
    size_t savedLen = fread(savedJson, 1, sizeof(savedJson) - 1, fp);
    fclose(fp);
    assert(savedLen > 0);
    cJSON *savedRoot = cJSON_Parse(savedJson);
    assert(savedRoot != NULL);
    cJSON *preserved = cJSON_GetObjectItem(savedRoot, "unknownUserField");
    assert(preserved != NULL && (int) cJSON_GetNumberValue(preserved) == 1234);
    cJSON *savedLang = cJSON_GetObjectItem(savedRoot, "language");
    assert(savedLang != NULL && cJSON_IsString(savedLang) &&
           strcmp(cJSON_GetStringValue(savedLang), "en") == 0);
    cJSON_Delete(savedRoot);

    // Round-trip back to French ("fr")
    parameters_setLanguage(UI_LANG_FR);
    assert(parameters_saveToPath(pFile));
    parameters_resetDefaults();
    parameters_setLanguage(UI_LANG_EN);
    parameters_initFromPath(pFile);
    assert(parameters_getLanguage() == UI_LANG_FR);
    remove(pFile);
}

static void test_ui_anim(void) {
    // 1. Easing monotonicity & bounds
    assert(ui_anim_easeOutCubic(-1.0f) == 0.0f);
    assert(ui_anim_easeOutCubic(0.0f) == 0.0f);
    assert(ui_anim_easeOutCubic(0.5f) > 0.8f && ui_anim_easeOutCubic(0.5f) < 0.95f);
    assert(ui_anim_easeOutCubic(1.0f) == 1.0f);
    assert(ui_anim_easeOutCubic(2.0f) == 1.0f);

    // 2. Critically-damped spring converges with ZERO overshoot
    UiSpring s;
    ui_spring_init(&s, 33.0f, 26.0f);
    ui_spring_setTarget(&s, 234.0f, false);
    assert(s.active);
    for (int i = 0; i < 40; ++i) {
        ui_spring_step(&s, 0.016f, 0.35f, 1.0f);
        assert(s.value >= 33.0f - 0.001f);
        assert(s.value <= 234.0f + 0.001f); // zero overshoot!
    }
    assert(!s.active);
    assert(fabsf(s.value - 234.0f) < 0.001f);

    // 3. Live-retargeting continuity (preserves position & velocity mid-flight)
    UiAnimState anim;
    ui_anim_init(&anim, true);
    ui_anim_focusMove(&anim, 33, 28, 234, 28, 171, 128, 1000);
    assert(ui_anim_isActive(&anim));
    ui_anim_tick(&anim, 1048); // 48ms into glide
    float midX = anim.focus.x.value;
    float midVx = anim.focus.x.velocity;
    assert(midX > 33.0f && midX < 234.0f);
    assert(midVx > 0.0f);
    ui_anim_focusMove(&anim, 234, 28, 435, 176, 171, 128, 1048);
    assert(fabsf(anim.focus.x.value - midX) < 0.001f);
    assert(fabsf(anim.focus.x.velocity - midVx) < 0.001f);
    for (uint32_t t = 1064; t <= 1600; t += 16) {
        ui_anim_tick(&anim, t);
    }
    assert(!anim.focus.active);
    assert(fabsf(anim.focus.x.value - 435.0f) < 0.01f);
    assert(fabsf(anim.focus.y.value - 176.0f) < 0.01f);

    // 4. Book-Zoom rect interpolation & screen transition lifecycle
    UiRect tile = {33, 28, 171, 128};
    UiRect full = {0, 0, 640, 480};
    UiRect mid = ui_rect_lerp(tile, full, 0.5f);
    assert(mid.x == 17 && mid.y == 14 && mid.w == 406 && mid.h == 304);
    ui_anim_startTransition(&anim, UI_TRANS_ZOOM_IN, 2000, 250, tile);
    assert(anim.transition.active);
    ui_anim_tick(&anim, 2125);
    assert(anim.transition.active && anim.transition.progress > 0.8f);
    ui_anim_tick(&anim, 2260);
    assert(!anim.transition.active && anim.transition.progress == 1.0f);

    // 5. Bounce & Child Lock wiggle decay cleanly back to 0
    ui_anim_triggerScreenBounce(&anim, -1, 3000);
    ui_anim_triggerLockWiggle(&anim, 3000);
    assert(ui_anim_isActive(&anim));
    ui_anim_tick(&anim, 3060);
    assert(anim.screenBounce.offset < 0.0f);
    ui_anim_tick(&anim, 3300);
    assert(!anim.screenBounce.active && anim.screenBounce.offset == 0.0f);
    assert(!anim.hud.lockWiggle.active && anim.hud.lockWiggle.offset == 0.0f);

    // 6. HUD slide in/out & uiAnimations=false instant mode
    ui_anim_hudSyncBar(&anim, UI_HUD_BAR_VOLUME, true, 140, 210, 4000);
    assert(ui_anim_isActive(&anim));

    // 7. iOS windowed page dots (1 page, <=7 pages, >7 pages start/middle/end)
    UiPageDots dots;
    ui_anim_computePageDots(0, 1, &dots);
    assert(dots.count == 0);
    ui_anim_computePageDots(2, 5, &dots);
    assert(dots.count == 5 && dots.activeSlot == 2 && dots.dotScale[2] > 1.0f);
    ui_anim_computePageDots(8, 18, &dots);
    assert(dots.count == 7 && dots.activeSlot == 3);
    assert(dots.dotScale[0] < 0.7f && dots.dotScale[6] < 0.7f); // both ends tapered!
    ui_anim_computePageDots(0, 18, &dots);
    assert(dots.count == 7 && dots.activeSlot == 0 && dots.dotScale[6] < 0.7f);
    ui_anim_computePageDots(17, 18, &dots);
    assert(dots.count == 7 && dots.activeSlot == 6 && dots.dotScale[0] < 0.7f);

    // 8. Floating pill toast, circular hold ring, star pop & smart 6s low-power ambient
    ui_anim_showToast(&anim, "+30s >>", 800, 6000);
    assert(anim.toast.active);
    ui_anim_tick(&anim, 6200);
    assert(anim.toast.slide >= 0.99f);
    ui_anim_showToast(&anim, "+60s >>", 800, 6500); // retarget stays open!
    assert(anim.toast.slide >= 0.99f);
    ui_anim_tick(&anim, 7600);
    assert(!anim.toast.active);

    ui_anim_setHoldRing(&anim, true, 320, 413, 44, 1.5f);
    assert(anim.holdRing.active && anim.holdRing.progress == 1.0f);
    ui_anim_setHoldRing(&anim, false, 0, 0, 24, 0.0f);
    ui_anim_triggerStarPop(&anim, 100, 100, true, 8000);
    assert(anim.starPop.active);
    ui_anim_tick(&anim, 8400);
    assert(!anim.starPop.active);
    // Let HUD slide finish so pure low-power ambient pacing (not high-rate 60fps) is exercised
    for (uint32_t t = 8416; t <= 8900; t += 16) {
        ui_anim_tick(&anim, t);
    }
    assert(!ui_anim_isActive(&anim));

    // Idle aura: 2.2s glow + 0.5s fadeout = 2.7s cutoff, exact 66ms deadline hits on first wakeup
    ui_anim_setAmbientGlow(&anim, true, 9000);
    assert(ui_anim_isAmbientActive(&anim));
    assert(ui_anim_tick(&anim, 9100));
    assert(anim.ambient.glowActive);
    uint32_t auraWait0 = ui_anim_ambientWaitMs(&anim, 9100);
    assert(auraWait0 == 67u);
    uint32_t auraWait16 = ui_anim_ambientWaitMs(&anim, 9116);
    assert(auraWait16 == 51u);
    assert(!ui_anim_tick(&anim, 9116)); // not due yet at 16ms
    assert(ui_anim_tick(&anim, 9116 + auraWait16)); // hits on very first wakeup!
    assert(ui_anim_ambientWaitMs(&anim, 9300) == 0u); // overdue -> immediate
    assert(ui_anim_tick(&anim, 11100) && anim.ambient.glowActive); // 2.1s < 2.2s still active
    assert(ui_anim_tick(&anim, 11400) && anim.ambient.glowActive); // 2.4s in fadeout (2.2s..2.7s)
    assert(ui_anim_tick(&anim, 11700)); // >= 2.7s (2200+500ms) -> auto-settles to 0fps!
    assert(!anim.ambient.glowActive && anim.ambient.glowIntensity == 0.0f);
    assert(!ui_anim_isAmbientActive(&anim));
    assert(ui_anim_ambientWaitMs(&anim, 11700) == 0u);

    // Live EQ: exact 48ms deadline hits on first wakeup even after 2ms present
    ui_anim_setAmbientEq(&anim, true, 16000);
    assert(ui_anim_isAmbientActive(&anim));
    float liveIn[3] = {0.85f, 0.45f, 0.92f};
    ui_anim_setLiveEqBars(&anim, liveIn, true);
    assert(ui_anim_tick(&anim, 16050));
    assert(ui_anim_ambientWaitMs(&anim, 16050) == 49u);
    uint32_t eqWait2 = ui_anim_ambientWaitMs(&anim, 16052);
    assert(eqWait2 == 47u);
    assert(!ui_anim_tick(&anim, 16052));
    assert(ui_anim_tick(&anim, 16052 + eqWait2)); // hits on very first wakeup!
    for (uint32_t t = 16150; t <= 16600; t += 50) {
        ui_anim_tick(&anim, t);
    }
    assert(anim.ambient.eqBars[0] > 0.70f && anim.ambient.eqBars[2] > 0.75f);
    ui_anim_setAmbientEq(&anim, false, 16700);

    // 9. Dynamic Cover Aura extraction (vibrant jewel tone vs monochrome gold fallback) & RGB cross-fade
    uint32_t tealCover[32 * 32];
    for (int i = 0; i < 32 * 32; ++i) tealCover[i] = 0xFF12B8A6u; // vibrant teal
    uint8_t ar = 0, ag = 0, ab = 0;
    ui_anim_extractAccentColor(tealCover, 32, 32, 32, 16, 8, 0, &ar, &ag, &ab);
    assert(ag > 200 && ab > 180 && ar < 100); // lifted luminous teal jewel tone!

    uint32_t bwCover[32 * 32];
    for (int i = 0; i < 32 * 32; ++i) bwCover[i] = (i & 1) ? 0xFFF0F0F0u : 0xFF202020u;
    ui_anim_extractAccentColor(bwCover, 32, 32, 32, 16, 8, 0, &ar, &ag, &ab);
    assert(ar == 255 && ag == 210 && ab == 80); // monochrome falls back cleanly to cozy Telmi Gold!

    ui_anim_setAmbientGlow(&anim, true, 17000);
    ui_anim_setAuraColor(&anim, 40, 220, 210, 17000);
    assert(ui_anim_isActive(&anim));
    for (uint32_t t = 17016; t <= 18000; t += 16) {
        ui_anim_tick(&anim, t);
    }
    assert(fabsf(anim.ambient.auraR.value - 40.0f) < 1.5f);
    assert(fabsf(anim.ambient.auraG.value - 220.0f) < 1.5f);
    assert(fabsf(anim.ambient.auraB.value - 210.0f) < 1.5f);

    // 10. uiAnimations=false instant fallback
    ui_anim_setEnabled(&anim, false);
    assert(!ui_anim_isActive(&anim) && !ui_anim_isAmbientActive(&anim));
    assert(anim.hud.barSlide.value == 1.0f);
    ui_anim_startTransition(&anim, UI_TRANS_PUSH, 19000, 240, tile);
    assert(!anim.transition.active && !ui_anim_isActive(&anim));
}

static void test_miyoo_fb(void) {
    // 1. 180-degree 1:1 rotation on odd width + padded strides with guard sentinels
    const int oddW = 19, oddH = 7, srcPitch = 23, dstPitch = 29;
    uint32_t oddSrc[23 * 7];
    uint32_t oddDst[29 * 8];
    const uint32_t guard = 0xDEADBEEFu;
    for (int i = 0; i < 23 * 7; ++i) oddSrc[i] = 0xCAFEBABEu;
    for (int i = 0; i < 29 * 8; ++i) oddDst[i] = guard;
    for (int y = 0; y < oddH; ++y) {
        for (int x = 0; x < oddW; ++x) {
            oddSrc[y * srcPitch + x] = 0xFF000000u | ((uint32_t) y << 8) | (uint32_t) x;
        }
    }
    miyoo_fb_blitRotate180_32(oddSrc, srcPitch, oddDst, dstPitch, oddW, oddH);
    for (int y = 0; y < oddH; ++y) {
        for (int x = 0; x < oddW; ++x) {
            uint32_t expected = oddSrc[(oddH - 1 - y) * srcPitch + (oddW - 1 - x)];
            assert(oddDst[y * dstPitch + x] == expected);
        }
        for (int x = oddW; x < dstPitch; ++x) {
            assert(oddDst[y * dstPitch + x] == guard); // padding untouched!
        }
    }
    for (int x = 0; x < dstPitch; ++x) {
        assert(oddDst[oddH * dstPitch + x] == guard); // trailing guard row untouched!
    }

    // 2. Full 640x480 1:1 180-degree rotation (exercises NEON/16px unrolled path)
    const int W = 640, H = 480;
    uint32_t *fbSrc = (uint32_t *) malloc((size_t) W * (size_t) H * sizeof(uint32_t));
    uint32_t *fbDst = (uint32_t *) malloc((size_t) W * (size_t) H * sizeof(uint32_t));
    assert(fbSrc != NULL && fbDst != NULL);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            fbSrc[y * W + x] = 0xFF000000u | ((uint32_t) y << 12) | (uint32_t) x;
        }
    }
    miyoo_fb_blitRotate180_32(fbSrc, W, fbDst, W, W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            uint32_t expected = 0xFF000000u | ((uint32_t) (H - 1 - y) << 12) | (uint32_t) (W - 1 - x);
            assert(fbDst[y * W + x] == expected);
        }
    }

    // 3. Miyoo Mini v4 752x560 LUT scale + 180-degree rotation
    const int v4W = 752, v4H = 560;
    int xLut[752], yLut[560];
    miyoo_fb_buildScaleRotate180Luts(W, H, v4W, v4H, xLut, yLut);
    assert(xLut[0] == W - 1 && xLut[v4W - 1] == 0);
    assert(yLut[0] == H - 1 && yLut[v4H - 1] == 0);
    for (int i = 1; i < v4W; ++i) {
        assert(xLut[i] >= 0 && xLut[i] < W && xLut[i] <= xLut[i - 1]);
    }
    for (int i = 1; i < v4H; ++i) {
        assert(yLut[i] >= 0 && yLut[i] < H && yLut[i] <= yLut[i - 1]);
    }

    // Fill 4 distinct ARGB8888 quadrants in 640x480 source
    const uint32_t cTL = 0xFFFF0000u; // Red
    const uint32_t cTR = 0xFF00FF00u; // Green
    const uint32_t cBL = 0xFF0000FFu; // Blue
    const uint32_t cBR = 0xFFFFFF00u; // Yellow
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            fbSrc[y * W + x] = (y < H / 2) ? ((x < W / 2) ? cTL : cTR)
                                           : ((x < W / 2) ? cBL : cBR);
        }
    }
    uint32_t *v4DstLut = (uint32_t *) malloc((size_t) v4W * (size_t) v4H * sizeof(uint32_t));
    uint32_t *v4DstNull = (uint32_t *) malloc((size_t) v4W * (size_t) v4H * sizeof(uint32_t));
    assert(v4DstLut != NULL && v4DstNull != NULL);
    miyoo_fb_blitScaleRotate180_32(fbSrc, W, H, W, v4DstLut, v4W, v4H, v4W, xLut, yLut);
    miyoo_fb_blitScaleRotate180_32(fbSrc, W, H, W, v4DstNull, v4W, v4H, v4W, NULL, NULL);
    // 180-degree rotation swaps diagonally opposite corners
    assert(v4DstLut[0] == cBR);
    assert(v4DstLut[v4W - 1] == cBL);
    assert(v4DstLut[(v4H - 1) * v4W] == cTR);
    assert(v4DstLut[(v4H - 1) * v4W + (v4W - 1)] == cTL);
    assert(memcmp(v4DstLut, v4DstNull, (size_t) v4W * (size_t) v4H * sizeof(uint32_t)) == 0);

    // Non-Miyoo host guard
    assert(!miyoo_fb_init());
    assert(!miyoo_fb_isActive());

    free(fbSrc);
    free(fbDst);
    free(v4DstLut);
    free(v4DstNull);
}

static void test_power_telemetry(void) {
    // 1. /proc/<pid>/stat tick parser (normal + comm with spaces/nested parens + malformed)
    unsigned long long ticks = 0ULL;
    const char *stat1 =
        "1234 (storyTeller) S 1 1234 1234 0 -1 4194304 512 0 12 0 150 45 0 0 20 0 3 0 999";
    assert(power_telemetry_parseProcStatTicks(stat1, &ticks) && ticks == 195ULL);

    const char *stat2 =
        "9876 (my (weird) proc 2) R 1 2 3 -1 -1 0 10 20 30 40 1000 250 5 6";
    assert(power_telemetry_parseProcStatTicks(stat2, &ticks) && ticks == 1250ULL);

    assert(!power_telemetry_parseProcStatTicks(NULL, &ticks));
    assert(!power_telemetry_parseProcStatTicks("123 no_parens", &ticks));
    assert(!power_telemetry_parseProcStatTicks("123 (short) S 1 2 3", &ticks));
    assert(!power_telemetry_parseProcStatTicks("123 (bad) S 1 2 3 4 5 6 7 8 9 10 abc 5", &ticks));

    // 2. /proc/interrupts summing (2 CPUs online vs CPU1 offline, ignores HW IRQ # in desc)
    const char *irqs2cpu =
        "           CPU0       CPU1\n"
        " 16:      12345       6789     GIC-0  29 Level     arch_timer\n"
        " 25:        100          0     GIC-0  42 Level     i2c\n"
        "IPI2:      5000       4321  Rescheduling interrupts\n"
        "Err:          0\n";
    assert(power_telemetry_sumInterrupts(irqs2cpu) ==
           (12345ULL + 6789ULL + 100ULL + 5000ULL + 4321ULL));

    const char *irqs1cpu =
        "           CPU0\n"
        " 16:      10000     GIC-0  29 Level     arch_timer\n"
        " 25:        250     GIC-0  42 Level     i2c\n";
    assert(power_telemetry_sumInterrupts(irqs1cpu) == 10250ULL);
    assert(power_telemetry_sumInterrupts(NULL) == 0ULL);
    assert(power_telemetry_sumInterrupts("") == 0ULL);

    // 3. CPU% tenths calculation
    assert(power_telemetry_calcCpuTenths(252ULL, 60000UL, 100L) == 42);
    assert(power_telemetry_calcCpuTenths(6000ULL, 60000UL, 100L) == 1000);
    assert(power_telemetry_calcCpuTenths(0ULL, 60000UL, 100L) == 0);
    assert(power_telemetry_calcCpuTenths(10ULL, 0UL, 100L) == -1);
    assert(power_telemetry_calcCpuTenths(10ULL, 60000UL, 0L) == -1);

    // 4. KV line formatting (populated + unavailable/charging)
    PowerTelemetrySample s;
    memset(&s, 0, sizeof(s));
    s.monotonicSec = 120;
    s.screenOn = false;
    s.playState = POWER_PLAY_PLAYING;
    s.cpuFreqKhz = 400000;
    snprintf(s.governor, sizeof(s.governor), "powersave");
    s.cpu1Online = 0;
    s.pwmDutyCycle = 0;
    s.batteryPct = 85;
    s.batteryVoltageMv = 3980;
    s.batteryCurrentMa = 181;
    s.batteryPowerMw = 720;
    s.cpuPercentTenths = 42;
    s.procTickDelta = 252;
    s.irqDelta = 4120;
    s.irqsPerSecTenths = 687;

    char line[256];
    assert(power_telemetry_formatLine(&s, line, sizeof(line)) > 0);
    assert(strcmp(line,
                  "t=120 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=85% vbat=3980mV ma=181mA mw=720mW cpu=4.2% ticks=252 irqs=4120 irqs_s=68.7") == 0);

    memset(&s, 0, sizeof(s));
    s.monotonicSec = 60;
    s.screenOn = true;
    s.playState = POWER_PLAY_IDLE;
    s.cpuFreqKhz = -1;
    s.cpu1Online = -1;
    s.pwmDutyCycle = -1;
    s.batteryPct = 500;
    s.batteryVoltageMv = -1;
    s.batteryCurrentMa = -1;
    s.batteryPowerMw = -1;
    s.cpuPercentTenths = -1;
    assert(power_telemetry_formatLine(&s, line, sizeof(line)) > 0);
    assert(strcmp(line,
                  "t=60 scr=on state=idle freq=na gov=na cpu1=na pwm=na bat=CHG vbat=na ma=na mw=na cpu=na ticks=0 irqs=0 irqs_s=0.0") == 0);

    // 4b. AXP JSON voltage & current_ma parsers
    assert(power_telemetry_parseAxpVoltageMv("{\"battery\":85, \"voltage\":3980, \"current_ma\":181, \"charging\":0}") == 3980);
    assert(power_telemetry_parseAxpVoltageMv("{\"voltage\" : 4120}") == 4120);
    assert(power_telemetry_parseAxpVoltageMv("{\"battery\":100, \"voltage\":0, \"charging\":3}") == -1);
    assert(power_telemetry_parseAxpVoltageMv("{\"battery\":50}") == -1);
    assert(power_telemetry_parseAxpVoltageMv("") == -1);
    assert(power_telemetry_parseAxpVoltageMv(NULL) == -1);

    assert(power_telemetry_parseAxpCurrentMa("{\"battery\":46, \"voltage\":3647, \"current_ma\":181, \"charging\":0}") == 181);
    assert(power_telemetry_parseAxpCurrentMa("{\"current_ma\" : 0}") == 0);
    assert(power_telemetry_parseAxpCurrentMa("{\"current_ma\": -5}") == -1);
    assert(power_telemetry_parseAxpCurrentMa("{\"current_ma\": 99999}") == -1);
    assert(power_telemetry_parseAxpCurrentMa("{\"battery\":50, \"voltage\":3800}") == -1);
    assert(power_telemetry_parseAxpCurrentMa("") == -1);
    assert(power_telemetry_parseAxpCurrentMa(NULL) == -1);

    // 4c. Calibrated 1S LiPo voltage-to-percent curve (all knees + 3736mV + monotonicity)
    assert(batmon_lipoMvToPercent(3000) == 0);
    assert(batmon_lipoMvToPercent(3400) == 0);
    assert(batmon_lipoMvToPercent(3520) == 5);
    assert(batmon_lipoMvToPercent(3600) == 15);
    assert(batmon_lipoMvToPercent(3680) == 30);
    assert(batmon_lipoMvToPercent(3730) == 45);
    assert(batmon_lipoMvToPercent(3790) == 60);
    assert(batmon_lipoMvToPercent(3870) == 75);
    assert(batmon_lipoMvToPercent(3960) == 88);
    assert(batmon_lipoMvToPercent(4080) == 97);
    assert(batmon_lipoMvToPercent(4150) == 100);
    assert(batmon_lipoMvToPercent(4250) == 100);
    int pct3736 = batmon_lipoMvToPercent(3736);
    assert(pct3736 >= 46 && pct3736 <= 47);
    int prevPct = 0;
    for (int mv = 3350; mv <= 4200; ++mv) {
        int curPct = batmon_lipoMvToPercent(mv);
        assert(curPct >= prevPct && curPct <= 100);
        prevPct = curPct;
    }

    // 5. Opt-in .powerlog gating & 60s flush lifecycle
    char root[512], tmpUpdate[560], cfgDir[580], flagFile[620], logFile[620], logsDir[580];
    snprintf(root, sizeof(root), "%s/telmi_unit_pt_%d", test_tmpDir(), (int) getpid());
    snprintf(tmpUpdate, sizeof(tmpUpdate), "%s/.tmp_update", root);
    snprintf(cfgDir, sizeof(cfgDir), "%s/config", tmpUpdate);
    snprintf(logsDir, sizeof(logsDir), "%s/logs", tmpUpdate);
    snprintf(flagFile, sizeof(flagFile), "%s/.powerlog", cfgDir);
    snprintf(logFile, sizeof(logFile), "%s/power.log", logsDir);

    mkdir(root, 0777);
    mkdir(tmpUpdate, 0777);
    mkdir(cfgDir, 0777);
    remove(flagFile);
    remove(logFile);

    hal_setRootPathOverride(root);
    time_resetForTest();
    time_setMockMonotonicMs(1000UL, true);

    power_telemetry_init();
    assert(!power_telemetry_isEnabled());
    time_setMockMonotonicMs(70000UL, true);
    power_telemetry_tick(true, POWER_PLAY_PLAYING, 80);
    assert(access(logFile, F_OK) != 0);

    FILE *fp = fopen(flagFile, "w");
    assert(fp != NULL);
    fclose(fp);

    time_setMockMonotonicMs(1000UL, true);
    power_telemetry_init();
    assert(power_telemetry_isEnabled());

    time_setMockMonotonicMs(60999UL, true);
    power_telemetry_tick(true, POWER_PLAY_PLAYING, 80);
    assert(access(logFile, F_OK) != 0);

    time_setMockMonotonicMs(61000UL, true);
    power_telemetry_tick(false, POWER_PLAY_PAUSED, 79);
    assert(access(logFile, F_OK) == 0);

    fp = fopen(logFile, "r");
    assert(fp != NULL);
    char logged[512] = "";
    assert(fgets(logged, sizeof(logged), fp) != NULL);
    assert(strstr(logged, "t=61 scr=off state=pause ") != NULL);
    assert(strstr(logged, " bat=79% ") != NULL);
    assert(fgets(logged, sizeof(logged), fp) == NULL);
    fclose(fp);

    power_telemetry_shutdown();
    assert(!power_telemetry_isEnabled());
    hal_setRootPathOverride(NULL);
    time_resetForTest();

    remove(logFile);
    remove(flagFile);
    rmdir(logsDir);
    rmdir(cfgDir);
    rmdir(tmpUpdate);
    rmdir(root);

    // 6. Wave 4: power_telemetry_parseLogText() (empty, 1 sample, multi-sample avg & drain)
    PowerTelemetrySummary sum;
    assert(!power_telemetry_parseLogText(NULL, &sum));
    assert(!power_telemetry_parseLogText("", &sum));
    assert(!power_telemetry_parseLogText("not a valid telemetry line\n", &sum));

    const char *oneSample =
        "t=60 scr=on state=idle freq=800000 gov=ondemand cpu1=1 pwm=40 bat=88% cpu=1.5% ticks=90 irqs=600 irqs_s=50.0\n";
    assert(power_telemetry_parseLogText(oneSample, &sum));
    assert(sum.sampleCount == 1 && sum.durationSec == 0u);
    assert(sum.startBat == 88 && sum.endBat == 88 && sum.drainPctPerHr == 0.0f);
    assert(sum.screenOnSamples == 1 && sum.screenOffSamples == 0);
    assert(sum.avgScreenOnFreqKhz == 800000u && fabsf(sum.avgScreenOnIrqs - 50.0f) < 0.01f);

    const char *multiSample =
        "t=60 scr=on state=idle freq=1000000 gov=ondemand cpu1=1 pwm=50 bat=CHG vbat=4180mV cpu=1.0% ticks=10 irqs=1000 irqs_s=100.0\n"
        "t=120 scr=on state=play freq=800000 gov=ondemand cpu1=1 pwm=50 bat=90% vbat=4020mV cpu=5.0% ticks=300 irqs=4800 irqs_s=80.0\n"
        "t=1920 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=85% cpu=3.0% ticks=180 irqs=2400 irqs_s=40.0\n"
        "t=3720 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=80% vbat=na cpu=3.0% ticks=180 irqs=1200 irqs_s=20.0\n";
    assert(power_telemetry_parseLogText(multiSample, &sum));
    assert(sum.sampleCount == 4 && sum.durationSec == 3660u);
    assert(sum.startBat == 90 && sum.endBat == 80);
    assert(fabsf(sum.drainPctPerHr - (10.0f * 3600.0f / 3660.0f)) < 0.01f);
    assert(sum.screenOnSamples == 2 && sum.screenOffSamples == 2);
    assert(sum.avgScreenOnFreqKhz == 900000u && sum.avgScreenOffFreqKhz == 400000u);
    assert(fabsf(sum.avgScreenOnIrqs - 90.0f) < 0.01f);
    assert(fabsf(sum.avgScreenOffIrqs - 30.0f) < 0.01f);
    assert(sum.avgScreenOnMw == 0 && sum.avgScreenOffMw == 0);

    // 6b. power_telemetry_parseLogText() with ma=/mw= ammeter fields
    const char *mwSamples =
        "t=60 scr=on state=idle freq=1000000 gov=ondemand cpu1=1 pwm=50 bat=CHG vbat=4120mV ma=0mA mw=0mW cpu=1.0% ticks=10 irqs=1000 irqs_s=100.0\n"
        "t=120 scr=on state=play freq=800000 gov=ondemand cpu1=1 pwm=50 bat=46% vbat=3647mV ma=181mA mw=660mW cpu=5.0% ticks=300 irqs=4800 irqs_s=80.0\n"
        "t=180 scr=on state=play freq=800000 gov=ondemand cpu1=1 pwm=50 bat=45% vbat=3640mV ma=192mA mw=700mW cpu=5.0% ticks=300 irqs=4800 irqs_s=80.0\n"
        "t=240 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=45% vbat=3690mV ma=85mA mw=314mW cpu=3.0% ticks=180 irqs=1200 irqs_s=20.0\n"
        "t=300 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=44% vbat=3685mV ma=89mA mw=326mW cpu=3.0% ticks=180 irqs=1200 irqs_s=20.0\n"
        "t=360 scr=off state=play freq=400000 gov=powersave cpu1=0 pwm=0 bat=44% vbat=na ma=na mw=na cpu=3.0% ticks=180 irqs=1200 irqs_s=20.0\n";
    assert(power_telemetry_parseLogText(mwSamples, &sum));
    assert(sum.sampleCount == 6 && sum.durationSec == 300u);
    assert(sum.avgScreenOnMw == 680);
    assert(sum.avgScreenOffMw == 320);
}

static void test_recent_store(void) {
    char root[512], savesDir[560], recentFile[600], customPath[600];
    snprintf(root, sizeof(root), "%s/telmi_unit_recent_%d", test_tmpDir(), (int) getpid());
    snprintf(savesDir, sizeof(savesDir), "%s/Saves", root);
    snprintf(recentFile, sizeof(recentFile), "%s/.recent", savesDir);
    snprintf(customPath, sizeof(customPath), "%s/telmi_unit_recent_custom.txt", test_tmpDir());
    mkdir(root, 0777);
    hal_setRootPathOverride(root);

    recent_store_clear();
    assert(recent_store_count() == 0);
    assert(recent_store_get(0) == NULL);
    assert(!recent_store_contains("alpha"));
    assert(recent_store_rank("alpha") == -1);

    // Invalid keys rejected
    assert(!recent_store_record(NULL));
    assert(!recent_store_record(""));
    assert(!recent_store_record("bad\nline"));

    // LRU ordering + deduplication
    assert(recent_store_record("story-a"));
    assert(recent_store_record("story-b"));
    assert(recent_store_record("story-c"));
    assert(recent_store_count() == 3);
    assert(recent_store_rank("story-c") == 0);
    assert(recent_store_rank("story-b") == 1);
    assert(recent_store_rank("story-a") == 2);

    assert(recent_store_record("story-a")); // promotes to MRU
    assert(recent_store_count() == 3);
    assert(strcmp(recent_store_get(0), "story-a") == 0);
    assert(strcmp(recent_store_get(1), "story-c") == 0);
    assert(strcmp(recent_store_get(2), "story-b") == 0);

    // Max-16 eviction
    for (int i = 0; i < 20; ++i) {
        char key[32];
        snprintf(key, sizeof(key), "pack-%02d", i);
        assert(recent_store_record(key));
    }
    assert(recent_store_count() == RECENT_STORE_MAX);
    assert(strcmp(recent_store_get(0), "pack-19") == 0);
    assert(strcmp(recent_store_get(RECENT_STORE_MAX - 1), "pack-04") == 0);
    assert(!recent_store_contains("pack-03"));
    assert(recent_store_rank("pack-19") == 0);
    assert(recent_store_rank("pack-04") == RECENT_STORE_MAX - 1);

    // Atomic save/load round-trip
    assert(recent_store_saveToPath(customPath));
    recent_store_clear();
    assert(recent_store_count() == 0);
    assert(recent_store_loadFromPath(customPath));
    assert(recent_store_count() == RECENT_STORE_MAX);
    assert(strcmp(recent_store_get(0), "pack-19") == 0);
    assert(strcmp(recent_store_get(RECENT_STORE_MAX - 1), "pack-04") == 0);

    hal_setRootPathOverride(NULL);
    remove(customPath);
    remove(recentFile);
    rmdir(savesDir);
    rmdir(root);
}

static void test_system_dvfs(void) {
    // Governor token matching
    assert(system_cpu_tokenInList("conservative ondemand userspace powersave performance\n", "ondemand"));
    assert(system_cpu_tokenInList("conservative ondemand userspace powersave performance", "powersave"));
    assert(system_cpu_tokenInList("powersave", "powersave"));
    assert(!system_cpu_tokenInList("conservative ondemand", "powersave"));
    assert(!system_cpu_tokenInList("ondemand_x", "ondemand"));
    assert(!system_cpu_tokenInList("", "ondemand"));
    assert(!system_cpu_tokenInList(NULL, "ondemand"));

    // Responsive max frequency selection (ascending, descending, non-1GHz OPP table, continuous)
    assert(system_cpu_selectResponsiveMaxFreq(
               400000, 1200000, "400000 600000 800000 1000000 1200000", 1000000) == 1000000);
    assert(system_cpu_selectResponsiveMaxFreq(
               400000, 1200000, "1200000 1000000 800000 600000 400000", 1000000) == 1000000);
    assert(system_cpu_selectResponsiveMaxFreq(
               400000, 1200000, "400000 600000 800000 1100000 1200000", 1000000) == 800000);
    assert(system_cpu_selectResponsiveMaxFreq(
               400000, 1200000, "", 1000000) == 1000000);
    assert(system_cpu_selectResponsiveMaxFreq(
               400000, 800000, NULL, 1000000) == 800000);
    assert(system_cpu_selectResponsiveMaxFreq(
               1200000, 1400000, "1200000 1400000", 1000000) == 1200000);

    // Responsive screen-ON min frequency floor (>= 600 MHz, capped at responsive max; screen-OFF still uses info_min)
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 1000000, "400000 600000 800000 1000000 1200000", 600000) == 600000);
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 1000000, "1200000 1000000 800000 600000 400000", 600000) == 600000);
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 1000000, "400000 500000 720000 1000000", 600000) == 720000);
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 500000, "400000 500000", 600000) == 500000);
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 1000000, "", 600000) == 600000);
    assert(system_cpu_selectResponsiveMinFreq(
               800000, 1000000, NULL, 600000) == 800000);
    assert(system_cpu_selectResponsiveMinFreq(
               400000, 500000, NULL, 600000) == 500000);
}

int main(void) {
    test_hal_paths();
    test_time_util();
    test_audio_dsp();
    test_atomic_file();
    test_nodes_index();
    test_thumb_cache();
    test_music_meta();
    test_battery_guard();
    test_parameters();
    test_ui_anim();
    test_miyoo_fb();
    test_power_telemetry();
    test_recent_store();
    test_system_dvfs();
    printf("ALL_REAL_MODULE_UNIT_TESTS_PASSED (14 suites)\n");
    return 0;
}
