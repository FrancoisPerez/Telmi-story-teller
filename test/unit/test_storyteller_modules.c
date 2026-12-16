#include <assert.h>
#include <math.h>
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
#include "ui_anim.h"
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
        "\"hapticFeedback\": false,"
        "\"uiAnimations\": false"
        "}"
    );
    fclose(fp);

    parameters_resetDefaults();
    assert(parameters_getUiAnimations());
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
    assert(!parameters_getUiAnimations());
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
    ui_anim_triggerStarPop(&anim, 100, 100, true, 8000);
    assert(anim.starPop.active);
    ui_anim_tick(&anim, 8400);
    assert(!anim.starPop.active);

    ui_anim_setAmbientGlow(&anim, true, 9000);
    assert(ui_anim_isAmbientActive(&anim));
    ui_anim_tick(&anim, 9100);
    assert(anim.ambient.glowActive);
    ui_anim_tick(&anim, 15600); // >6.5s idle -> auto-settles to 0fps!
    assert(!anim.ambient.glowActive && anim.ambient.glowIntensity == 0.0f);

    ui_anim_setAmbientEq(&anim, true, 16000);
    ui_anim_tick(&anim, 16100);
    assert(anim.ambient.eqBars[0] > 0.0f && anim.ambient.eqBars[0] <= 1.0f);
    ui_anim_setAmbientEq(&anim, false, 16200);

    // 9. uiAnimations=false instant fallback
    ui_anim_setEnabled(&anim, false);
    assert(!ui_anim_isActive(&anim) && !ui_anim_isAmbientActive(&anim));
    assert(anim.hud.barSlide.value == 1.0f);
    ui_anim_startTransition(&anim, UI_TRANS_PUSH, 17000, 240, tile);
    assert(!anim.transition.active && !ui_anim_isActive(&anim));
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
    test_ui_anim();
    printf("ALL_REAL_MODULE_UNIT_TESTS_PASSED (9 suites)\n");
    return 0;
}
