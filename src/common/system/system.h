#ifndef SYSTEM_H__
#define SYSTEM_H__

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "clock.h"
#include "utils/flags.h"

// system directories
#define GPIO_DIR1 "/sys/class/gpio/"
#define GPIO_DIR2 "/sys/devices/gpiochip0/gpio/"
#define PWM_DIR "/sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/"
#define CPU_DIR "/sys/devices/system/cpu/cpufreq/policy0/"

#define CPU_INFO_MIN_FREQ CPU_DIR "cpuinfo_min_freq"
#define CPU_INFO_MAX_FREQ CPU_DIR "cpuinfo_max_freq"
#define CPU_SCALING_MIN_FREQ CPU_DIR "scaling_min_freq"
#define CPU_SCALING_MAX_FREQ CPU_DIR "scaling_max_freq"
#define CPU_SCALING_CUR_FREQ CPU_DIR "scaling_cur_freq"
#define CPU_SCALING_SETSPEED CPU_DIR "scaling_setspeed"
#define CPU_SCALING_GOVERNOR CPU_DIR "scaling_governor"
#define CPU_SCALING_AVAIL_GOVERNORS CPU_DIR "scaling_available_governors"
#define CPU_SCALING_AVAIL_FREQS CPU_DIR "scaling_available_frequencies"
#define CPU1_ONLINE "/sys/devices/system/cpu/cpu1/online"

// Target screen-ON DVFS band (kHz):
//   - Floor >= 600 MHz prevents SSD202D ondemand 400<->1000 MHz ramp jitter & audio pops on sound starts.
//   - Ceiling <= 1000 MHz stays off the inefficient 1.2 GHz high-voltage rail while keeping 60fps UI snappy.
//   - Screen-OFF powersave still clamps hard to cpuinfo_min_freq (400 MHz) + cpu1=0 for deep sleep!
#define CPU_RESPONSIVE_MIN_KHZ 600000U
#define CPU_RESPONSIVE_MAX_KHZ 1000000U

#define system_powersave_on() system_powersave(true)
#define system_powersave_off() system_powersave(false)

typedef struct {
    bool probed;
    bool cpufreq_available;
    bool powersave_active;
    bool profile_initialized;
    uint32_t info_min_freq;
    uint32_t info_max_freq;
    uint32_t profile_min_freq;
    uint32_t profile_max_freq;
    uint32_t saved_min_freq;
    uint32_t saved_max_freq;
    char saved_governor[32];
    int saved_cpu1_online;
} SystemCpuDvfsState;

static SystemCpuDvfsState system_cpu_dvfs;

static inline bool system_sysfsReadStr(const char *path, char *out, size_t outSize)
{
    if (path == NULL || out == NULL || outSize < 2) {
        return false;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        out[0] = '\0';
        return false;
    }
    ssize_t n = read(fd, out, outSize - 1);
    close(fd);
    if (n <= 0) {
        out[0] = '\0';
        return false;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' ||
                     out[n - 1] == ' ' || out[n - 1] == '\t')) {
        out[--n] = '\0';
    }
    return n > 0;
}

static inline bool system_sysfsReadUint(const char *path, uint32_t *outVal)
{
    if (outVal == NULL) {
        return false;
    }
    char buf[64];
    if (!system_sysfsReadStr(path, buf, sizeof(buf))) {
        return false;
    }
    char *end = NULL;
    unsigned long val = strtoul(buf, &end, 10);
    if (end == buf || *end != '\0' || val > 0xFFFFFFFFUL) {
        return false;
    }
    *outVal = (uint32_t)val;
    return true;
}

static inline bool system_sysfsReadInt(const char *path, int *outVal)
{
    if (outVal == NULL) {
        return false;
    }
    char buf[64];
    if (!system_sysfsReadStr(path, buf, sizeof(buf))) {
        return false;
    }
    char *end = NULL;
    long val = strtol(buf, &end, 10);
    if (end == buf || *end != '\0') {
        return false;
    }
    *outVal = (int)val;
    return true;
}

static inline bool system_sysfsWriteStr(const char *path, const char *val)
{
    if (path == NULL || val == NULL || val[0] == '\0') {
        return false;
    }
    int fd = open(path, O_WRONLY);
    if (fd < 0) {
        return false;
    }
    size_t len = strlen(val);
    ssize_t written = write(fd, val, len);
    close(fd);
    return written == (ssize_t)len;
}

static inline bool system_sysfsWriteUint(const char *path, uint32_t val)
{
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "%u", val);
    if (len <= 0 || (size_t)len >= sizeof(buf)) {
        return false;
    }
    return system_sysfsWriteStr(path, buf);
}

static inline bool system_cpu_tokenInList(const char *list, const char *token)
{
    if (list == NULL || token == NULL || token[0] == '\0') {
        return false;
    }
    size_t tokenLen = strlen(token);
    const char *p = list;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            p++;
        }
        if ((size_t)(p - start) == tokenLen && memcmp(start, token, tokenLen) == 0) {
            return true;
        }
    }
    return false;
}

static inline uint32_t system_cpu_selectResponsiveMaxFreq(uint32_t minFreq,
                                                          uint32_t maxFreq,
                                                          const char *availFreqs,
                                                          uint32_t targetMaxKhz)
{
    if (availFreqs != NULL && availFreqs[0] != '\0') {
        uint32_t bestLeTarget = 0;
        uint32_t lowestAvail = 0;
        const char *p = availFreqs;
        while (*p != '\0') {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
                p++;
            }
            if (*p == '\0') {
                break;
            }
            char *end = NULL;
            unsigned long v = strtoul(p, &end, 10);
            if (end == p) {
                while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
                    p++;
                }
                continue;
            }
            if (v > 0 && v <= 0xFFFFFFFFUL) {
                uint32_t fv = (uint32_t)v;
                if (lowestAvail == 0 || fv < lowestAvail) {
                    lowestAvail = fv;
                }
                if ((minFreq == 0 || fv >= minFreq) &&
                    (maxFreq == 0 || fv <= maxFreq) &&
                    fv <= targetMaxKhz &&
                    fv > bestLeTarget) {
                    bestLeTarget = fv;
                }
            }
            p = end;
        }
        if (bestLeTarget > 0) {
            return bestLeTarget;
        }
        if (lowestAvail > 0) {
            return lowestAvail;
        }
    }

    if (maxFreq == 0) {
        return minFreq;
    }
    if (maxFreq <= targetMaxKhz) {
        return maxFreq;
    }
    if (minFreq > targetMaxKhz) {
        return minFreq;
    }
    return targetMaxKhz;
}

static inline uint32_t system_cpu_selectResponsiveMinFreq(uint32_t minFreq,
                                                          uint32_t maxFreq,
                                                          const char *availFreqs,
                                                          uint32_t targetMinKhz)
{
    if (availFreqs != NULL && availFreqs[0] != '\0') {
        uint32_t bestGeTarget = 0;
        uint32_t highestValid = 0;
        const char *p = availFreqs;
        while (*p != '\0') {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
                p++;
            }
            if (*p == '\0') {
                break;
            }
            char *end = NULL;
            unsigned long v = strtoul(p, &end, 10);
            if (end == p) {
                while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
                    p++;
                }
                continue;
            }
            if (v > 0 && v <= 0xFFFFFFFFUL) {
                uint32_t fv = (uint32_t)v;
                if ((minFreq == 0 || fv >= minFreq) &&
                    (maxFreq == 0 || fv <= maxFreq)) {
                    if (fv > highestValid) {
                        highestValid = fv;
                    }
                    if (fv >= targetMinKhz &&
                        (bestGeTarget == 0 || fv < bestGeTarget)) {
                        bestGeTarget = fv;
                    }
                }
            }
            p = end;
        }
        if (bestGeTarget > 0) {
            return bestGeTarget;
        }
        if (highestValid > 0) {
            return highestValid;
        }
    }

    if (maxFreq > 0 && targetMinKhz > maxFreq) {
        return maxFreq;
    }
    if (minFreq > targetMinKhz) {
        return minFreq;
    }
    return targetMinKhz;
}

static inline bool system_cpu_hasGovernor(const char *gov, bool *availReadable)
{
    char avail[256];
    if (!system_sysfsReadStr(CPU_SCALING_AVAIL_GOVERNORS, avail, sizeof(avail))) {
        if (availReadable != NULL) {
            *availReadable = false;
        }
        return false;
    }
    if (availReadable != NULL) {
        *availReadable = true;
    }
    return system_cpu_tokenInList(avail, gov);
}

static inline bool system_cpu_trySetGovernor(const char *gov)
{
    if (gov == NULL || gov[0] == '\0') {
        return false;
    }
    bool readable = false;
    bool listed = system_cpu_hasGovernor(gov, &readable);
    if (readable && !listed) {
        return false;
    }
    return system_sysfsWriteStr(CPU_SCALING_GOVERNOR, gov);
}

static inline void system_cpu_probe(void)
{
    if (system_cpu_dvfs.probed) {
        return;
    }
    system_cpu_dvfs.probed = true;

    uint32_t min_f = 0;
    uint32_t max_f = 0;
    if (!system_sysfsReadUint(CPU_INFO_MIN_FREQ, &min_f) || min_f == 0) {
        system_sysfsReadUint(CPU_SCALING_MIN_FREQ, &min_f);
    }
    if (!system_sysfsReadUint(CPU_INFO_MAX_FREQ, &max_f) || max_f == 0) {
        system_sysfsReadUint(CPU_SCALING_MAX_FREQ, &max_f);
    }

    char avail_freqs[512] = "";
    if (system_sysfsReadStr(CPU_SCALING_AVAIL_FREQS, avail_freqs, sizeof(avail_freqs))) {
        const char *p = avail_freqs;
        uint32_t tbl_min = 0;
        uint32_t tbl_max = 0;
        while (*p != '\0') {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
                p++;
            }
            if (*p == '\0') {
                break;
            }
            char *end = NULL;
            unsigned long v = strtoul(p, &end, 10);
            if (end == p) {
                while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
                    p++;
                }
                continue;
            }
            if (v > 0 && v <= 0xFFFFFFFFUL) {
                uint32_t fv = (uint32_t)v;
                if (tbl_min == 0 || fv < tbl_min) {
                    tbl_min = fv;
                }
                if (fv > tbl_max) {
                    tbl_max = fv;
                }
            }
            p = end;
        }
        if (min_f == 0) {
            min_f = tbl_min;
        }
        if (max_f == 0) {
            max_f = tbl_max;
        }
    }

    if (min_f > 0 && max_f > 0 && max_f >= min_f) {
        system_cpu_dvfs.cpufreq_available = true;
        system_cpu_dvfs.info_min_freq = min_f;
        system_cpu_dvfs.info_max_freq = max_f;
        system_cpu_dvfs.profile_max_freq = system_cpu_selectResponsiveMaxFreq(
            min_f, max_f, avail_freqs, CPU_RESPONSIVE_MAX_KHZ);
        system_cpu_dvfs.profile_min_freq = system_cpu_selectResponsiveMinFreq(
            min_f, system_cpu_dvfs.profile_max_freq, avail_freqs, CPU_RESPONSIVE_MIN_KHZ);
    }
}

/**
 * @brief Creates the file `/tmp/.offOrder`,
 * which is used by `runtime.sh` for knowing when to show shutdown screen.
 *
 */
void system_shutdown(void)
{
    temp_flag_set(".offOrder", true);
    system_clock_get();
    system_clock_save();
    sync();
}

/**
 * @brief Initialize responsive screen-ON DVFS profile.
 *
 * Configures `ondemand` (with safe fallbacks), `scaling_min_freq >= 600000 kHz`
 * (lowest available OPP >= 600 MHz, capped at responsive max to prevent 400 MHz audio pop jitter),
 * and `scaling_max_freq <= 1000000 kHz` (picked from available frequencies when present)
 * to keep 60fps UI snappy while avoiding the inefficient 1.2 GHz high-voltage rail.
 */
static inline void system_cpu_initPerformanceProfile(void)
{
    system_cpu_probe();
    if (!system_cpu_dvfs.cpufreq_available) {
        return;
    }

    int cpu1 = -1;
    if (system_sysfsReadInt(CPU1_ONLINE, &cpu1) && cpu1 == 0) {
        system_sysfsWriteStr(CPU1_ONLINE, "1");
    }

    uint32_t info_min = system_cpu_dvfs.info_min_freq;
    uint32_t target_min = system_cpu_dvfs.profile_min_freq;
    uint32_t target_max = system_cpu_dvfs.profile_max_freq;
    if (target_min == 0 || target_min > target_max) {
        target_min = info_min;
    }
    uint32_t applied_min = target_min;
    uint32_t applied_max = target_max;

    uint32_t cur_max = 0;
    system_sysfsReadUint(CPU_SCALING_MAX_FREQ, &cur_max);

    if (cur_max == 0 || target_min <= cur_max) {
        if (!system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, target_min)) {
            if (target_min != info_min && system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, info_min)) {
                applied_min = info_min;
            }
        }
        if (!system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, target_max)) {
            if (target_max != system_cpu_dvfs.info_max_freq &&
                system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, system_cpu_dvfs.info_max_freq)) {
                applied_max = system_cpu_dvfs.info_max_freq;
            }
        }
    } else {
        if (!system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, target_max)) {
            if (target_max != system_cpu_dvfs.info_max_freq &&
                system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, system_cpu_dvfs.info_max_freq)) {
                applied_max = system_cpu_dvfs.info_max_freq;
            }
        }
        if (!system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, target_min)) {
            if (target_min != info_min && system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, info_min)) {
                applied_min = info_min;
            }
        }
    }

    if (!system_cpu_trySetGovernor("ondemand")) {
        if (!system_cpu_trySetGovernor("interactive")) {
            system_cpu_trySetGovernor("schedutil");
        }
    }

    system_cpu_dvfs.profile_min_freq = applied_min;
    system_cpu_dvfs.profile_max_freq = applied_max;
    system_cpu_dvfs.profile_initialized = true;
    system_cpu_dvfs.powersave_active = false;
}

/**
 * @brief Toggle hardware DVFS powersave mode (typically tied to screen OFF/ON).
 *
 * @param enabled true: offline cpu1, clamp min/max to cpuinfo_min_freq, select powersave;
 *                false: bring cpu1 online, restore responsive max/governor/min.
 */
void system_powersave(bool enabled)
{
    if (enabled == system_cpu_dvfs.powersave_active) {
        return;
    }

    system_cpu_probe();

    if (enabled) {
        // Save current hardware state for clean restoration
        system_cpu_dvfs.saved_min_freq = 0;
        system_cpu_dvfs.saved_max_freq = 0;
        system_cpu_dvfs.saved_governor[0] = '\0';
        system_cpu_dvfs.saved_cpu1_online = -1;

        system_sysfsReadUint(CPU_SCALING_MIN_FREQ, &system_cpu_dvfs.saved_min_freq);
        system_sysfsReadUint(CPU_SCALING_MAX_FREQ, &system_cpu_dvfs.saved_max_freq);
        system_sysfsReadStr(CPU_SCALING_GOVERNOR, system_cpu_dvfs.saved_governor,
                            sizeof(system_cpu_dvfs.saved_governor));
        system_sysfsReadInt(CPU1_ONLINE, &system_cpu_dvfs.saved_cpu1_online);

        // Offline secondary core when screen is off
        if (system_cpu_dvfs.saved_cpu1_online == 1) {
            system_sysfsWriteStr(CPU1_ONLINE, "0");
        }

        if (system_cpu_dvfs.cpufreq_available) {
            uint32_t min_f = system_cpu_dvfs.info_min_freq;
            // Lower min first so max clamp never fails with EINVAL
            system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, min_f);
            system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, min_f);

            if (!system_cpu_trySetGovernor("powersave")) {
                if (system_cpu_trySetGovernor("userspace")) {
                    system_sysfsWriteUint(CPU_SCALING_SETSPEED, min_f);
                } else {
                    system_cpu_trySetGovernor("ondemand");
                }
            }
        }

        system_cpu_dvfs.powersave_active = true;
    } else {
        // Bring secondary core back online first so governor timers attach to both CPUs
        if (system_cpu_dvfs.saved_cpu1_online == 1) {
            system_sysfsWriteStr(CPU1_ONLINE, "1");
        }

        if (system_cpu_dvfs.cpufreq_available) {
            uint32_t min_f = system_cpu_dvfs.info_min_freq;
            uint32_t restore_max = 0;

            if (system_cpu_dvfs.profile_initialized) {
                if (system_cpu_dvfs.saved_max_freq > min_f &&
                    system_cpu_dvfs.saved_max_freq <= system_cpu_dvfs.profile_max_freq) {
                    restore_max = system_cpu_dvfs.saved_max_freq;
                } else {
                    restore_max = system_cpu_dvfs.profile_max_freq;
                }
            } else {
                restore_max = (system_cpu_dvfs.saved_max_freq > 0)
                                  ? system_cpu_dvfs.saved_max_freq
                                  : system_cpu_dvfs.info_max_freq;
            }

            uint32_t floor_min =
                (system_cpu_dvfs.profile_initialized && system_cpu_dvfs.profile_min_freq >= min_f)
                    ? system_cpu_dvfs.profile_min_freq
                    : min_f;
            if (restore_max > 0 && floor_min > restore_max) {
                floor_min = (min_f <= restore_max) ? min_f : restore_max;
            }
            uint32_t restore_min =
                (system_cpu_dvfs.saved_min_freq >= floor_min &&
                 (restore_max == 0 || system_cpu_dvfs.saved_min_freq <= restore_max))
                    ? system_cpu_dvfs.saved_min_freq
                    : floor_min;

            // Raise max first so restoring min never fails with EINVAL
            if (restore_max > 0) {
                if (!system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, restore_max) &&
                    restore_max != system_cpu_dvfs.info_max_freq) {
                    system_sysfsWriteUint(CPU_SCALING_MAX_FREQ, system_cpu_dvfs.info_max_freq);
                    restore_max = system_cpu_dvfs.info_max_freq;
                }
            }

            const char *restored_gov = "";
            if (system_cpu_dvfs.saved_governor[0] != '\0' &&
                strcmp(system_cpu_dvfs.saved_governor, "powersave") != 0) {
                if (system_cpu_trySetGovernor(system_cpu_dvfs.saved_governor)) {
                    restored_gov = system_cpu_dvfs.saved_governor;
                } else if (system_cpu_trySetGovernor("ondemand")) {
                    restored_gov = "ondemand";
                }
            } else if (system_cpu_trySetGovernor("ondemand")) {
                restored_gov = "ondemand";
            } else if (system_cpu_dvfs.saved_governor[0] != '\0' &&
                       system_cpu_trySetGovernor(system_cpu_dvfs.saved_governor)) {
                restored_gov = system_cpu_dvfs.saved_governor;
            }

            if (strcmp(restored_gov, "userspace") == 0 && restore_max > 0) {
                system_sysfsWriteUint(CPU_SCALING_SETSPEED, restore_max);
            }

            if (restore_min > 0) {
                if (!system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, restore_min) &&
                    restore_min != min_f) {
                    system_sysfsWriteUint(CPU_SCALING_MIN_FREQ, min_f);
                }
            }
        }

        system_cpu_dvfs.powersave_active = false;
    }
}

#endif // SYSTEM_H__
