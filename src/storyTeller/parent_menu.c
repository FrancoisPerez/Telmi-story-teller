#include "parent_menu.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app_parameters.h"
#include "app_state.h"
#include "mp3_reader.h"
#include "power_telemetry.h"
#include "sdl_helper.h"
#include "time_util.h"

#define PM_TAB_SETTINGS 0
#define PM_TAB_POWER    1
#define PM_TAB_COUNT    2

#define PM_SETTINGS_ROWS 9
#define PM_POWER_ROWS    2

#define PM_POWER_REFRESH_MS 2000UL

static const int kAutoPlayValues[] = {0, 1, 2, 3, -1};
static const int kAutoPlayCount = (int) (sizeof(kAutoPlayValues) / sizeof(kAutoPlayValues[0]));

static const int kScreenOnValues[] = {60, 120, 180, 300, 600};
static const int kScreenOnCount = (int) (sizeof(kScreenOnValues) / sizeof(kScreenOnValues[0]));

static const int kScreenOffValues[] = {300, 600, 900, 1800, 3600};
static const int kScreenOffCount = (int) (sizeof(kScreenOffValues) / sizeof(kScreenOffValues[0]));

static bool pm_open = false;
static bool pm_dirty = false;
static int pm_activeTab = PM_TAB_SETTINGS;
static int pm_settingsRow = 0;
static int pm_powerRow = 0;

// Cached 5%-step volume percentages while the menu is open
static int pm_volMaxPct = 60;
static int pm_volStartupPct = 30;

// Cached Power Dashboard snapshot (refreshed on open, tab switch, toggle, and every ~2s)
static unsigned long pm_lastRefreshMs = 0;
static int pm_liveBattery = -1;
static int pm_liveVbatMv = -1;
static int pm_liveCurrentMa = -1;
static int pm_livePowerMw = -1;
static uint32_t pm_liveCpuKhz = 0;
static char pm_liveCpuGov[32] = "na";
static bool pm_summaryValid = false;
static PowerTelemetrySummary pm_summary;

static inline const char *pm_tr(const char *fr, const char *en) {
    return (parameters_getLanguage() == UI_LANG_EN) ? en : fr;
}

static int pm_snapPct5(int pct, int minPct, int maxPct) {
    int snapped = ((pct + 2) / 5) * 5;
    if (snapped < minPct) snapped = minPct;
    if (snapped > maxPct) snapped = maxPct;
    return snapped;
}

static int pm_findNearestIndex(const int *arr, int count, int val) {
    for (int i = 0; i < count; ++i) {
        if (arr[i] == val) {
            return i;
        }
    }
    int best = 0;
    int bestDiff = (arr[0] >= val) ? (arr[0] - val) : (val - arr[0]);
    for (int i = 1; i < count; ++i) {
        int diff = (arr[i] >= val) ? (arr[i] - val) : (val - arr[i]);
        if (diff < bestDiff) {
            bestDiff = diff;
            best = i;
        }
    }
    return best;
}

static void pm_syncVolumeFromParams(void) {
    int sysMax = parameters_getSystemAudioVolumeMax();
    if (sysMax <= 0) sysMax = 25;

    int rawMax = parameters_getAudioVolumeMax();
    int rawStart = parameters_getAudioVolumeStartup();
    int maxPct = (rawMax * 100 + sysMax / 2) / sysMax;
    int startPct = (rawStart * 100 + sysMax / 2) / sysMax;

    pm_volMaxPct = pm_snapPct5(maxPct, 20, 100);
    pm_volStartupPct = pm_snapPct5(startPct, 10, pm_volMaxPct);
}

static void pm_refreshPowerStats(void) {
    pm_liveBattery = app_battery_getPercentage();
    pm_liveVbatMv = -1;
    pm_liveCurrentMa = -1;
    pm_livePowerMw = -1;
    (void) power_telemetry_getLivePower(&pm_liveVbatMv, &pm_liveCurrentMa, &pm_livePowerMw);
    power_telemetry_getLiveCpu(&pm_liveCpuKhz, pm_liveCpuGov, sizeof(pm_liveCpuGov));
    memset(&pm_summary, 0, sizeof(pm_summary));
    pm_summaryValid = power_telemetry_readSummary(&pm_summary);
    pm_lastRefreshMs = time_monotonicMs();
}

static void pm_formatBatToken(int bat, char *out, size_t outSize) {
    if (bat == 500) {
        snprintf(out, outSize, "CHG");
    } else if (bat >= 0 && bat <= 100) {
        snprintf(out, outSize, "%d%%", bat);
    } else {
        snprintf(out, outSize, "N/A");
    }
}

static void pm_adjustSetting(int row, int dir) {
    bool changed = false;

    switch (row) {
        case 0: { // Max Volume (20%..100% in 5% steps)
            int next = pm_volMaxPct + dir * 5;
            if (next < 20) next = 20;
            if (next > 100) next = 100;
            if (next != pm_volMaxPct) {
                pm_volMaxPct = next;
                if (pm_volStartupPct > pm_volMaxPct) {
                    pm_volStartupPct = pm_volMaxPct;
                }
                parameters_setAudioVolumeMax((double) pm_volMaxPct / 100.0);
                app_volume_enforceCap();
                changed = true;
            }
            break;
        }
        case 1: { // Startup Volume (10%..Max in 5% steps)
            int next = pm_volStartupPct + dir * 5;
            if (next < 10) next = 10;
            if (next > pm_volMaxPct) next = pm_volMaxPct;
            if (next != pm_volStartupPct) {
                pm_volStartupPct = next;
                parameters_setAudioVolumeStartup((double) pm_volStartupPct / 100.0);
                changed = true;
            }
            break;
        }
        case 2: { // Haptic Feedback (Off / Confirm / Full)
            int cur = (int) parameters_getHapticMode();
            int next = cur + dir;
            if (next < (int) HAPTIC_OFF) next = (int) HAPTIC_OFF;
            if (next > (int) HAPTIC_FULL) next = (int) HAPTIC_FULL;
            if (next != cur) {
                HapticMode mode = (HapticMode) next;
                parameters_setHapticMode(mode);
                if (mode == HAPTIC_CONFIRM_ONLY || mode == HAPTIC_FULL) {
                    hal_haptics_confirm();
                }
                changed = true;
            }
            break;
        }
        case 3: { // Auto-Level Audio (On / Off)
            bool next = !parameters_getAudioAutoLevel();
            parameters_setAudioAutoLevel(next);
            audio_setAutoLevel(next);
            changed = true;
            break;
        }
        case 4: { // Night Warm Audio (On / Off)
            bool next = !parameters_getNightModeWarmAudio();
            parameters_setNightModeWarmAudio(next);
            if (parameters_isNightModeActive()) {
                audio_setWarmEq(next);
            }
            changed = true;
            break;
        }
        case 5: { // Next-Episode Auto-Play (Off / 1 / 2 / 3 / Unlimited)
            int idx = pm_findNearestIndex(kAutoPlayValues, kAutoPlayCount, parameters_getAutoPlayLimit());
            int nextIdx = idx + dir;
            if (nextIdx < 0) nextIdx = 0;
            if (nextIdx >= kAutoPlayCount) nextIdx = kAutoPlayCount - 1;
            if (nextIdx != idx) {
                parameters_setAutoPlayLimit(kAutoPlayValues[nextIdx]);
                changed = true;
            }
            break;
        }
        case 6: { // Screen-ON Auto-Off (60 / 120 / 180 / 300 / 600 sec)
            int idx = pm_findNearestIndex(kScreenOnValues, kScreenOnCount, parameters_getScreenOnInactivityTime());
            int nextIdx = idx + dir;
            if (nextIdx < 0) nextIdx = 0;
            if (nextIdx >= kScreenOnCount) nextIdx = kScreenOnCount - 1;
            if (nextIdx != idx) {
                parameters_setScreenOnInactivityTime(kScreenOnValues[nextIdx]);
                autosleep_init(parameters_getScreenOnInactivityTime(),
                               parameters_getScreenOffInactivityTime());
                changed = true;
            }
            break;
        }
        case 7: { // Screen-OFF Auto-Off (300 / 600 / 900 / 1800 / 3600 sec)
            int idx = pm_findNearestIndex(kScreenOffValues, kScreenOffCount, parameters_getScreenOffInactivityTime());
            int nextIdx = idx + dir;
            if (nextIdx < 0) nextIdx = 0;
            if (nextIdx >= kScreenOffCount) nextIdx = kScreenOffCount - 1;
            if (nextIdx != idx) {
                parameters_setScreenOffInactivityTime(kScreenOffValues[nextIdx]);
                autosleep_init(parameters_getScreenOnInactivityTime(),
                               parameters_getScreenOffInactivityTime());
                changed = true;
            }
            break;
        }
        case 8: { // Language (Français / English)
            (void) dir;
            UiLanguage next = (parameters_getLanguage() == UI_LANG_FR) ? UI_LANG_EN : UI_LANG_FR;
            parameters_setLanguage(next);
            changed = true;
            break;
        }
        default:
            break;
    }

    if (changed) {
        pm_dirty = true;
        if (row != 2) {
            hal_haptics_tap();
        }
    }
}

static void pm_togglePowerFlag(int row) {
    if (row == 0) {
        bool next = !power_telemetry_isEnabled();
        power_telemetry_setPowerLogEnabled(next);
        hal_haptics_confirm();
        pm_refreshPowerStats();
    } else if (row == 1) {
        bool next = !power_telemetry_isLoggingEnabled();
        power_telemetry_setLoggingEnabled(next);
        hal_haptics_confirm();
    }
}

static void pm_drawHeaderAndChrome(void) {
    const SDL_Color colTitle = {255, 255, 255, 255};
    const SDL_Color colTabActive = {26, 14, 44, 255};
    const SDL_Color colTabInactive = {196, 188, 218, 255};
    const SDL_Color colFooter = {178, 170, 204, 255};

    // Deep midnight plum backdrop
    video_clearAppSurface(16, 11, 28);

    // Apple-style dark frosted modal container (600x452 centered in 640x480)
    video_drawRoundedRectAlpha(20, 14, 600, 452, 18, 32, 22, 52, 246);
    video_drawRoundedBorderAlpha(20, 14, 600, 452, 18, 2, 128, 108, 172, 92);

    // Top title
    video_drawTextLeft(pm_tr("Menu Parent", "Parent Menu"), fontBold24, colTitle, 40, 26);

    // Segmented tab control (L1 / R1)
    video_drawRoundedRectAlpha(366, 23, 234, 38, 19, 18, 12, 32, 238);
    video_drawRoundedBorderAlpha(366, 23, 234, 38, 19, 1, 132, 112, 176, 72);

    const char *tabSettings = pm_tr("Réglages", "Settings");
    const char *tabPower = pm_tr("Batterie", "Power");
    if (pm_activeTab == PM_TAB_SETTINGS) {
        video_drawRoundedRectAlpha(370, 26, 112, 32, 16, 255, 186, 0, 255);
        video_drawTextCenter(tabSettings, fontBold18, colTabActive, 426, 30);
        video_drawTextCenter(tabPower, fontRegular18, colTabInactive, 540, 30);
    } else {
        video_drawRoundedRectAlpha(484, 26, 112, 32, 16, 255, 186, 0, 255);
        video_drawTextCenter(tabSettings, fontRegular18, colTabInactive, 426, 30);
        video_drawTextCenter(tabPower, fontBold18, colTabActive, 540, 30);
    }

    // Header & footer subtle frosted dividers
    video_drawRoundedRectAlpha(36, 72, 568, 1, 0, 145, 126, 190, 56);
    video_drawRoundedRectAlpha(36, 428, 568, 1, 0, 145, 126, 190, 52);

    // Footer hint bar
    video_drawTextCenter(
        pm_tr("L1/R1 Onglet  Haut/Bas Choisir  Gauche/Droite Changer  B Fermer",
              "L1/R1 Tab   Up/Down Select   Left/Right Change   B Close"),
        fontRegular16, colFooter, 320, 436);
}

static void pm_drawSelectableRow(int y, bool selected, const char *label, const char *value,
                                 SDL_Color valueColor) {
    const SDL_Color colLabelSel = {255, 255, 255, 255};
    const SDL_Color colLabelNorm = {226, 220, 240, 255};
    const SDL_Color colValSel = {255, 206, 72, 255};

    if (selected) {
        video_drawRoundedRectAlpha(36, y, 568, 34, 10, 255, 186, 0, 44);
        video_drawRoundedBorderAlpha(36, y, 568, 34, 10, 2, 255, 186, 0, 232);
        video_drawRoundedRectAlpha(43, y + 7, 4, 20, 2, 255, 186, 0, 255);
    } else {
        video_drawRoundedRectAlpha(36, y, 568, 34, 10, 46, 33, 72, 148);
    }

    video_drawTextLeft(label, selected ? fontBold18 : fontRegular18,
                       selected ? colLabelSel : colLabelNorm, 56, y + 6);

    char valBuf[64];
    if (selected) {
        snprintf(valBuf, sizeof(valBuf), "< %s >", value);
        video_drawTextRight(valBuf, fontBold18, colValSel, 586, y + 6);
    } else {
        video_drawTextRight(value, fontRegular18, valueColor, 586, y + 6);
    }
}

static void pm_drawSettingsTab(void) {
    static const char *const kLabelsFr[PM_SETTINGS_ROWS] = {
        "Volume max",
        "Volume démarrage",
        "Vibrations",
        "Niveau auto",
        "Son doux nuit",
        "Épisode suivant",
        "Veille écran allumé",
        "Veille écran éteint",
        "Langue"
    };
    static const char *const kLabelsEn[PM_SETTINGS_ROWS] = {
        "Max Volume",
        "Startup Volume",
        "Haptic Feedback",
        "Auto-Level Audio",
        "Night Warm Audio",
        "Next-Episode Auto-Play",
        "Screen-ON Auto-Off",
        "Screen-OFF Auto-Off",
        "Language"
    };

    const bool isEn = (parameters_getLanguage() == UI_LANG_EN);
    const char *const *labels = isEn ? kLabelsEn : kLabelsFr;

    const SDL_Color colNeutral = {218, 212, 234, 255};
    const SDL_Color colOn = {112, 232, 158, 255};
    const SDL_Color colOff = {166, 158, 188, 255};

    for (int i = 0; i < PM_SETTINGS_ROWS; ++i) {
        char val[32];
        SDL_Color vCol = colNeutral;

        switch (i) {
            case 0:
                snprintf(val, sizeof(val), "%d%%", pm_volMaxPct);
                break;
            case 1:
                snprintf(val, sizeof(val), "%d%%", pm_volStartupPct);
                break;
            case 2: {
                HapticMode mode = parameters_getHapticMode();
                if (mode == HAPTIC_OFF) {
                    snprintf(val, sizeof(val), "%s", isEn ? "Off" : "Non");
                    vCol = colOff;
                } else if (mode == HAPTIC_FULL) {
                    snprintf(val, sizeof(val), "%s", isEn ? "Full" : "Complet");
                    vCol = colOn;
                } else {
                    snprintf(val, sizeof(val), "%s", isEn ? "Confirm" : "Confirm.");
                    vCol = colOn;
                }
                break;
            }
            case 3: {
                bool on = parameters_getAudioAutoLevel();
                snprintf(val, sizeof(val), "%s", on ? (isEn ? "On" : "Oui") : (isEn ? "Off" : "Non"));
                vCol = on ? colOn : colOff;
                break;
            }
            case 4: {
                bool on = parameters_getNightModeWarmAudio();
                snprintf(val, sizeof(val), "%s", on ? (isEn ? "On" : "Oui") : (isEn ? "Off" : "Non"));
                vCol = on ? colOn : colOff;
                break;
            }
            case 5: {
                int lim = parameters_getAutoPlayLimit();
                if (lim < 0) {
                    snprintf(val, sizeof(val), "%s", isEn ? "Unlimited" : "Illimité");
                } else if (lim == 0) {
                    snprintf(val, sizeof(val), "%s", isEn ? "Off" : "Non");
                    vCol = colOff;
                } else {
                    snprintf(val, sizeof(val), "%d", lim);
                }
                break;
            }
            case 6: {
                int sec = parameters_getScreenOnInactivityTime();
                int mins = (sec + 30) / 60;
                if (mins < 1) mins = 1;
                snprintf(val, sizeof(val), "%d min", mins);
                break;
            }
            case 7: {
                int sec = parameters_getScreenOffInactivityTime();
                int mins = (sec + 30) / 60;
                if (mins < 1) mins = 1;
                snprintf(val, sizeof(val), "%d min", mins);
                break;
            }
            case 8: {
                snprintf(val, sizeof(val), "%s", isEn ? "English" : "Français");
                vCol = colOn;
                break;
            }
            default:
                val[0] = '\0';
                break;
        }

        int ry = 80 + i * 38;
        pm_drawSelectableRow(ry, (i == pm_settingsRow), labels[i], val, vCol);
    }
}

static void pm_drawPowerTab(void) {
    const bool isEn = (parameters_getLanguage() == UI_LANG_EN);
    const SDL_Color colMuted = {174, 166, 200, 255};
    const SDL_Color colWhite = {255, 255, 255, 255};
    const SDL_Color colAmber = {255, 200, 70, 255};
    const SDL_Color colGreen = {112, 232, 158, 255};
    const SDL_Color colRed = {245, 102, 102, 255};
    const SDL_Color colSoft = {216, 210, 234, 255};
    const SDL_Color colOff = {166, 158, 188, 255};

    // --- Card 1: Top Live Summary Card (y=84..170) ---
    video_drawRoundedRectAlpha(36, 84, 568, 86, 14, 44, 30, 68, 214);
    video_drawRoundedBorderAlpha(36, 84, 568, 86, 14, 1, 134, 114, 178, 68);

    // Column dividers inside summary card
    video_drawRoundedRectAlpha(225, 98, 1, 58, 0, 140, 120, 185, 50);
    video_drawRoundedRectAlpha(415, 98, 1, 58, 0, 140, 120, 185, 50);

    // Col 1: Battery + live V / mA / mW ammeter
    video_drawTextCenter(isEn ? "BATTERY" : "BATTERIE", fontRegular16, colMuted, 130, 90);
    char batBuf[32];
    char pwrBuf[32] = "";
    SDL_Color batCol = colMuted;
    if (pm_liveBattery == 500) {
        snprintf(batBuf, sizeof(batBuf), "%s", isEn ? "Charging" : "En charge");
        batCol = colAmber;
        if (pm_liveVbatMv > 0 && pm_liveCurrentMa >= 0 && pm_livePowerMw >= 0) {
            snprintf(pwrBuf, sizeof(pwrBuf), "%d.%02d V \xC2\xB7 %d mA",
                     pm_liveVbatMv / 1000, (pm_liveVbatMv % 1000) / 10, pm_liveCurrentMa);
        } else if (pm_liveVbatMv > 0) {
            snprintf(pwrBuf, sizeof(pwrBuf), "%d.%02d V",
                     pm_liveVbatMv / 1000, (pm_liveVbatMv % 1000) / 10);
        }
    } else if (pm_liveBattery >= 0 && pm_liveBattery <= 100) {
        if (pm_liveVbatMv > 0) {
            snprintf(batBuf, sizeof(batBuf), "%d%% \xC2\xB7 %d.%02d V",
                     pm_liveBattery, pm_liveVbatMv / 1000, (pm_liveVbatMv % 1000) / 10);
        } else {
            snprintf(batBuf, sizeof(batBuf), "%d%%", pm_liveBattery);
        }
        if (pm_liveBattery > 40) {
            batCol = colGreen;
        } else if (pm_liveBattery >= 15) {
            batCol = colAmber;
        } else {
            batCol = colRed;
        }
        if (pm_liveCurrentMa >= 0 && pm_livePowerMw >= 0) {
            snprintf(pwrBuf, sizeof(pwrBuf), "%d mA \xC2\xB7 %d mW",
                     pm_liveCurrentMa, pm_livePowerMw);
        }
    } else {
        snprintf(batBuf, sizeof(batBuf), "N/A");
    }
    if (pwrBuf[0] != '\0') {
        video_drawTextCenter(batBuf, fontBold20, batCol, 130, 114);
        video_drawTextCenter(pwrBuf, fontRegular16, colSoft, 130, 143);
    } else {
        video_drawTextCenter(batBuf, fontBold24, batCol, 130, 120);
    }

    // Col 2: Live CPU freq & governor
    video_drawTextCenter(isEn ? "LIVE CPU" : "CPU LIVE", fontRegular16, colMuted, 320, 94);
    char cpuBuf[32];
    if (pm_liveCpuKhz > 0) {
        snprintf(cpuBuf, sizeof(cpuBuf), "%u MHz", (unsigned) ((pm_liveCpuKhz + 500u) / 1000u));
    } else {
        snprintf(cpuBuf, sizeof(cpuBuf), "N/A");
    }
    video_drawTextCenter(cpuBuf, fontBold20, colWhite, 320, 116);
    video_drawTextCenter(pm_liveCpuGov, fontRegular16, colAmber, 320, 143);

    // Col 3: Direct /dev/fb0 status
    video_drawTextCenter(isEn ? "DISPLAY" : "ÉCRAN", fontRegular16, colMuted, 510, 94);
    bool directFb = video_isDirectFbActive();
    video_drawTextCenter(directFb ? "Direct FB (0 Hz)" : "SDL",
                         fontBold18, directFb ? colGreen : colSoft, 510, 124);

    // --- Card 2: power.log Session Stats Card (y=182..318) ---
    video_drawRoundedRectAlpha(36, 182, 568, 136, 14, 44, 30, 68, 214);
    video_drawRoundedBorderAlpha(36, 182, 568, 136, 14, 1, 134, 114, 178, 68);

    video_drawTextLeft(isEn ? "power.log Session Stats" : "Stats session power.log",
                       fontBold18, colAmber, 52, 192);
    if (pm_summaryValid && pm_summary.sampleCount > 0) {
        char sampBuf[32];
        snprintf(sampBuf, sizeof(sampBuf), isEn ? "%d samples" : "%d mesures", pm_summary.sampleCount);
        video_drawTextRight(sampBuf, fontRegular16, colMuted, 588, 194);
    }
    video_drawRoundedRectAlpha(52, 218, 536, 1, 0, 140, 120, 185, 48);

    if (pm_summaryValid && pm_summary.sampleCount > 0) {
        char durBuf[32];
        char batRangeBuf[48];
        char drainBuf[32];
        char bStart[12], bEnd[12];

        snprintf(durBuf, sizeof(durBuf), isEn ? "Duration: %um" : "Durée : %um",
                 (unsigned) (pm_summary.durationSec / 60u));
        pm_formatBatToken(pm_summary.startBat, bStart, sizeof(bStart));
        pm_formatBatToken(pm_summary.endBat, bEnd, sizeof(bEnd));
        snprintf(batRangeBuf, sizeof(batRangeBuf), isEn ? "Battery: %s -> %s" : "Batterie : %s -> %s",
                 bStart, bEnd);

        if (pm_summary.durationSec >= 300u) {
            snprintf(drainBuf, sizeof(drainBuf), isEn ? "Drain: %.1f%%/hr" : "Conso : %.1f%%/h",
                     (double) pm_summary.drainPctPerHr);
        } else {
            snprintf(drainBuf, sizeof(drainBuf), "%s", isEn ? "Drain: N/A" : "Conso : N/A");
        }

        video_drawTextLeft(durBuf, fontRegular18, colWhite, 52, 227);
        video_drawTextCenter(batRangeBuf, fontRegular18, colSoft, 320, 227);
        video_drawTextRight(drainBuf, fontBold18,
                            (pm_summary.durationSec >= 300u) ? colAmber : colMuted, 588, 227);

        char onBuf[64];
        if (pm_summary.screenOnSamples > 0) {
            unsigned onMhz = (unsigned) ((pm_summary.avgScreenOnFreqKhz + 500u) / 1000u);
            if (pm_summary.avgScreenOnMw > 0) {
                snprintf(onBuf, sizeof(onBuf), "%u MHz \xC2\xB7 %.0f irq/s \xC2\xB7 %d mW",
                         onMhz, (double) pm_summary.avgScreenOnIrqs, pm_summary.avgScreenOnMw);
            } else {
                snprintf(onBuf, sizeof(onBuf), "%u MHz \xC2\xB7 %.0f irq/s",
                         onMhz, (double) pm_summary.avgScreenOnIrqs);
            }
        } else {
            snprintf(onBuf, sizeof(onBuf), "--");
        }
        video_drawTextLeft(isEn ? "Screen-ON avg" : "Écran allumé moy.", fontRegular18, colMuted, 52, 258);
        video_drawTextRight(onBuf, fontRegular18, colWhite, 588, 258);

        char offBuf[64];
        if (pm_summary.screenOffSamples > 0) {
            unsigned offMhz = (unsigned) ((pm_summary.avgScreenOffFreqKhz + 500u) / 1000u);
            if (pm_summary.avgScreenOffMw > 0) {
                snprintf(offBuf, sizeof(offBuf), "%u MHz \xC2\xB7 %.0f irq/s \xC2\xB7 %d mW",
                         offMhz, (double) pm_summary.avgScreenOffIrqs, pm_summary.avgScreenOffMw);
            } else {
                snprintf(offBuf, sizeof(offBuf), "%u MHz \xC2\xB7 %.0f irq/s",
                         offMhz, (double) pm_summary.avgScreenOffIrqs);
            }
        } else {
            snprintf(offBuf, sizeof(offBuf), "--");
        }
        video_drawTextLeft(isEn ? "Screen-OFF avg" : "Écran éteint moy.", fontRegular18, colMuted, 52, 286);
        video_drawTextRight(offBuf, fontRegular18, colWhite, 588, 286);
    } else {
        video_drawTextCenter(
            isEn ? "No power.log samples yet (enable Power Log & run >1m)"
                 : "Aucune donnée power.log (activez + >1 min)",
            fontRegular18, colMuted, 320, 256);
    }

    // --- Interactive Flag Toggle Rows (y=330 and y=372) ---
    bool powerLogOn = power_telemetry_isEnabled();
    bool debugLogOn = power_telemetry_isLoggingEnabled();
    const char *onStr = isEn ? "On" : "Oui";
    const char *offStr = isEn ? "Off" : "Non";

    pm_drawSelectableRow(330, (pm_powerRow == 0),
                         isEn ? "Power Log (.powerlog)" : "Journal énergie (.powerlog)",
                         powerLogOn ? onStr : offStr, powerLogOn ? colGreen : colOff);
    pm_drawSelectableRow(372, (pm_powerRow == 1),
                         isEn ? "Debug Log (.logging)" : "Journal debug (.logging)",
                         debugLogOn ? onStr : offStr, debugLogOn ? colGreen : colOff);
}

bool parent_menu_isOpen(void) {
    return pm_open;
}

void parent_menu_open(void) {
    pm_open = true;
    pm_dirty = false;
    pm_activeTab = PM_TAB_SETTINGS;
    pm_settingsRow = 0;
    pm_powerRow = 0;
    pm_syncVolumeFromParams();
    pm_refreshPowerStats();
    autosleep_keepAwake();
    parent_menu_render();
}

void parent_menu_close(void) {
    if (!pm_open) {
        return;
    }
    pm_open = false;
    if (pm_dirty) {
        parameters_save();
        pm_dirty = false;
    }
}

bool parent_menu_handleKey(const HalKeyEvent *ev) {
    if (!pm_open || ev == NULL || ev->action != HAL_KEY_PRESSED) {
        return false;
    }

    autosleep_keepAwake();

    switch (ev->button) {
        case HAL_BTN_B:
        case HAL_BTN_MENU:
            hal_haptics_tap();
            parent_menu_close();
            return true;

        case HAL_BTN_L1:
            pm_activeTab = (pm_activeTab + PM_TAB_COUNT - 1) % PM_TAB_COUNT;
            if (pm_activeTab == PM_TAB_POWER) {
                pm_refreshPowerStats();
            }
            hal_haptics_tap();
            parent_menu_render();
            return false;

        case HAL_BTN_R1:
            pm_activeTab = (pm_activeTab + 1) % PM_TAB_COUNT;
            if (pm_activeTab == PM_TAB_POWER) {
                pm_refreshPowerStats();
            }
            hal_haptics_tap();
            parent_menu_render();
            return false;

        case HAL_BTN_UP:
            if (pm_activeTab == PM_TAB_SETTINGS) {
                pm_settingsRow = (pm_settingsRow + PM_SETTINGS_ROWS - 1) % PM_SETTINGS_ROWS;
            } else {
                pm_powerRow = (pm_powerRow + PM_POWER_ROWS - 1) % PM_POWER_ROWS;
            }
            hal_haptics_tap();
            parent_menu_render();
            return false;

        case HAL_BTN_DOWN:
            if (pm_activeTab == PM_TAB_SETTINGS) {
                pm_settingsRow = (pm_settingsRow + 1) % PM_SETTINGS_ROWS;
            } else {
                pm_powerRow = (pm_powerRow + 1) % PM_POWER_ROWS;
            }
            hal_haptics_tap();
            parent_menu_render();
            return false;

        case HAL_BTN_LEFT:
            if (pm_activeTab == PM_TAB_SETTINGS) {
                pm_adjustSetting(pm_settingsRow, -1);
            } else {
                pm_togglePowerFlag(pm_powerRow);
            }
            parent_menu_render();
            return false;

        case HAL_BTN_RIGHT:
            if (pm_activeTab == PM_TAB_SETTINGS) {
                pm_adjustSetting(pm_settingsRow, 1);
            } else {
                pm_togglePowerFlag(pm_powerRow);
            }
            parent_menu_render();
            return false;

        case HAL_BTN_A:
            if (pm_activeTab == PM_TAB_SETTINGS) {
                if (pm_settingsRow == 2 || pm_settingsRow == 3 ||
                    pm_settingsRow == 4 || pm_settingsRow == 5 ||
                    pm_settingsRow == 8) {
                    pm_adjustSetting(pm_settingsRow, 1);
                    parent_menu_render();
                }
            } else {
                pm_togglePowerFlag(pm_powerRow);
                parent_menu_render();
            }
            return false;

        default:
            return false;
    }
}

void parent_menu_tick(void) {
    if (!pm_open || pm_activeTab != PM_TAB_POWER || !hal_display_isEnabled()) {
        return;
    }
    unsigned long nowMs = time_monotonicMs();
    if ((nowMs - pm_lastRefreshMs) >= PM_POWER_REFRESH_MS) {
        pm_refreshPowerStats();
        parent_menu_render();
    }
}

void parent_menu_render(void) {
    if (!pm_open) {
        return;
    }
    pm_drawHeaderAndChrome();
    if (pm_activeTab == PM_TAB_SETTINGS) {
        pm_drawSettingsTab();
    } else {
        pm_drawPowerTab();
    }
    video_presentModal();
}
