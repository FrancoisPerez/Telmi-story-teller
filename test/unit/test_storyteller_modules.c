#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app_parameters.h"
#include "audio_dsp.h"
#include "battery_guard.h"
#include "hal_paths.h"
#include "music_meta.h"
#include "nodes_index.h"
#include "thumb_cache.h"
#include "time_util.h"
#include "cjson/cJSON.h"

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
    const char *tmpDir = "/tmp/telmi_unit_thumbs";
    const char *srcFile = "/tmp/telmi_unit_src_cover.png";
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

    assert(thumb_cache_saveArgb(tmpDir, srcFile, 4, dst, 4, 4));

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
    assert(!thumb_cache_load(tmpDir, srcFile, 4, &loaded));

    // Save translucent image -> stored as ARGB8888
    dst[0] = 0x80FF8000u;
    assert(thumb_cache_saveArgb(tmpDir, srcFile, 4, dst, 4, 4));
    assert(thumb_cache_load(tmpDir, srcFile, 4, &loaded));
    assert(loaded.pixfmt == THUMB_FMT_ARGB8888 && loaded.byteSize == 4 * 4 * 4);
    thumb_image_free(&loaded);

    remove(srcFile);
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
    const char *pFile = "/tmp/telmi_unit_params.json";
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
        "\"nightModeRememberPlaylist\": true,"
        "\"hapticFeedback\": false"
        "}"
    );
    fclose(fp);

    parameters_resetDefaults();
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
    assert(parameters_getNightModeRememberPlaylist());
    assert(!parameters_getHapticFeedback());
    remove(pFile);
}

int main(void) {
    test_hal_paths();
    test_time_util();
    test_audio_dsp();
    test_nodes_index();
    test_thumb_cache();
    test_music_meta();
    test_battery_guard();
    test_parameters();
    printf("ALL_REAL_MODULE_UNIT_TESTS_PASSED (8 suites)\n");
    return 0;
}
