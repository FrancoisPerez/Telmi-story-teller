#include "power_telemetry.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hal_paths.h"
#include "time_util.h"

static bool pt_enabled = false;
static bool pt_hasBaseline = false;
static unsigned long pt_lastSampleMs = 0;
static unsigned long long pt_lastProcTicks = 0;
static bool pt_hasProcBaseline = false;
static unsigned long long pt_lastIrqs = 0;
static int pt_lastIrqCpuCols = -1;
static bool pt_hasIrqBaseline = false;
static long pt_ticksPerSec = 100;
static char pt_logPath[512] = "";

static bool pt_readSysfsStr(const char *path, char *out, size_t outSize) {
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

static bool pt_readSysfsInt(const char *path, int *outVal) {
    if (outVal == NULL) {
        return false;
    }
    char buf[64];
    if (!pt_readSysfsStr(path, buf, sizeof(buf))) {
        return false;
    }
    char *end = NULL;
    long val = strtol(buf, &end, 10);
    if (end == buf || *end != '\0') {
        return false;
    }
    *outVal = (int) val;
    return true;
}

static int pt_readCpuFreqKhz(void) {
    int val = -1;
    if (pt_readSysfsInt("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", &val)) {
        return val;
    }
    if (pt_readSysfsInt("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &val)) {
        return val;
    }
    return -1;
}

static void pt_readGovernor(char *out, size_t outSize) {
    if (out == NULL || outSize == 0) {
        return;
    }
    if (pt_readSysfsStr("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", out, outSize)) {
        return;
    }
    if (pt_readSysfsStr("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", out, outSize)) {
        return;
    }
    snprintf(out, outSize, "na");
}

static int pt_readCpu1Online(void) {
    int val = -1;
    if (pt_readSysfsInt("/sys/devices/system/cpu/cpu1/online", &val)) {
        return val;
    }
    return -1;
}

static int pt_readPwmDutyCycle(void) {
#ifdef PLATFORM_MIYOOMINI
    int val = -1;
    if (pt_readSysfsInt("/sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/pwm0/duty_cycle", &val)) {
        return val;
    }
    if (pt_readSysfsInt("/sys/class/pwm/pwmchip0/pwm0/duty_cycle", &val)) {
        return val;
    }
    return -1;
#else
    return -1;
#endif
}

bool power_telemetry_parseProcStatTicks(const char *statLine, unsigned long long *outTicks) {
    if (statLine == NULL || outTicks == NULL) {
        return false;
    }
    const char *rparen = strrchr(statLine, ')');
    if (rparen == NULL) {
        return false;
    }
    const char *p = rparen + 1;

    // Skip 11 fields after "(comm)": state (3) through cmajflt (13).
    for (int field = 0; field < 11; ++field) {
        while (*p != '\0' && isspace((unsigned char) *p)) {
            p++;
        }
        if (*p == '\0') {
            return false;
        }
        while (*p != '\0' && !isspace((unsigned char) *p)) {
            p++;
        }
    }

    // Field 14: utime
    while (*p != '\0' && isspace((unsigned char) *p)) {
        p++;
    }
    if (!isdigit((unsigned char) *p)) {
        return false;
    }
    char *end = NULL;
    unsigned long long utime = strtoull(p, &end, 10);
    if (end == p || (*end != '\0' && !isspace((unsigned char) *end))) {
        return false;
    }
    p = end;

    // Field 15: stime
    while (*p != '\0' && isspace((unsigned char) *p)) {
        p++;
    }
    if (!isdigit((unsigned char) *p)) {
        return false;
    }
    unsigned long long stime = strtoull(p, &end, 10);
    if (end == p || (*end != '\0' && !isspace((unsigned char) *end))) {
        return false;
    }

    *outTicks = utime + stime;
    return true;
}

static int pt_countHeaderCpus(const char *line, size_t len) {
    int count = 0;
    size_t i = 0;
    while (i < len) {
        while (i < len && isspace((unsigned char) line[i])) {
            i++;
        }
        if (i >= len) {
            break;
        }
        size_t start = i;
        while (i < len && !isspace((unsigned char) line[i])) {
            i++;
        }
        size_t tokLen = i - start;
        if (tokLen >= 4 && memcmp(line + start, "CPU", 3) == 0 &&
            isdigit((unsigned char) line[start + 3])) {
            count++;
        }
    }
    return count;
}

static unsigned long long pt_parseInterruptLine(const char *line, size_t len, int maxCpuCols) {
    const char *colon = (const char *) memchr(line, ':', len);
    if (colon == NULL) {
        return 0ULL;
    }

    const char *p = colon + 1;
    const char *endLine = line + len;
    unsigned long long rowSum = 0ULL;
    int cols = 0;

    while (p < endLine && (maxCpuCols <= 0 || cols < maxCpuCols)) {
        while (p < endLine && isspace((unsigned char) *p)) {
            p++;
        }
        if (p >= endLine) {
            break;
        }
        const char *tokStart = p;
        bool allDigits = true;
        while (p < endLine && !isspace((unsigned char) *p)) {
            if (!isdigit((unsigned char) *p)) {
                allDigits = false;
            }
            p++;
        }
        if (!allDigits || p == tokStart) {
            break;
        }
        unsigned long long val = 0ULL;
        for (const char *d = tokStart; d < p; ++d) {
            val = val * 10ULL + (unsigned long long) (*d - '0');
        }
        rowSum += val;
        cols++;
    }

    return rowSum;
}

unsigned long long power_telemetry_sumInterrupts(const char *interruptsText) {
    if (interruptsText == NULL) {
        return 0ULL;
    }

    unsigned long long total = 0ULL;
    int numCpus = 0;
    const char *p = interruptsText;

    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t lineLen = (nl != NULL) ? (size_t) (nl - p) : strlen(p);

        if (numCpus == 0 && memchr(p, ':', lineLen) == NULL) {
            int hdrCpus = pt_countHeaderCpus(p, lineLen);
            if (hdrCpus > 0) {
                numCpus = hdrCpus;
            }
        } else if (memchr(p, ':', lineLen) != NULL) {
            total += pt_parseInterruptLine(p, lineLen, numCpus);
        }

        if (nl == NULL) {
            break;
        }
        p = nl + 1;
    }

    return total;
}

static bool pt_readProcSelfTicks(unsigned long long *outTicks) {
    char buf[1024];
    int fd = open("/proc/self/stat", O_RDONLY);
    if (fd < 0) {
        return false;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    return power_telemetry_parseProcStatTicks(buf, outTicks);
}

static bool pt_readProcInterrupts(unsigned long long *outTotal, int *outNumCpus) {
    if (outTotal == NULL) {
        return false;
    }
    FILE *fp = fopen("/proc/interrupts", "r");
    if (fp == NULL) {
        return false;
    }

    char line[2048];
    unsigned long long total = 0ULL;
    int numCpus = 0;

    while (fgets(line, (int) sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        bool hadNewline = (len > 0 && line[len - 1] == '\n');

        if (numCpus == 0 && memchr(line, ':', len) == NULL) {
            int hdrCpus = pt_countHeaderCpus(line, len);
            if (hdrCpus > 0) {
                numCpus = hdrCpus;
            }
        } else if (memchr(line, ':', len) != NULL) {
            total += pt_parseInterruptLine(line, len, numCpus);
        }

        if (!hadNewline) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
            }
        }
    }

    fclose(fp);
    *outTotal = total;
    if (outNumCpus != NULL) {
        *outNumCpus = numCpus;
    }
    return true;
}

int power_telemetry_calcCpuTenths(unsigned long long tickDelta,
                                  unsigned long elapsedMs,
                                  long ticksPerSec) {
    if (elapsedMs == 0UL || ticksPerSec <= 0) {
        return -1;
    }
    unsigned long long denom = (unsigned long long) elapsedMs * (unsigned long long) ticksPerSec;
    if (denom == 0ULL) {
        return -1;
    }
    // 100.0% => 1000 tenths; elapsedSec = elapsedMs / 1000 => factor = 1000 * 1000 = 1000000
    unsigned long long tenths = (tickDelta * 1000000ULL + (denom / 2ULL)) / denom;
    if (tenths > 99999ULL) {
        tenths = 99999ULL;
    }
    return (int) tenths;
}

size_t power_telemetry_formatLine(const PowerTelemetrySample *sample,
                                  char *out,
                                  size_t outSize) {
    if (sample == NULL || out == NULL || outSize == 0) {
        return 0;
    }

    const char *scrStr = sample->screenOn ? "on" : "off";
    const char *stateStr = "idle";
    if (sample->playState == POWER_PLAY_PLAYING) {
        stateStr = "play";
    } else if (sample->playState == POWER_PLAY_PAUSED) {
        stateStr = "pause";
    }

    char freqBuf[24];
    if (sample->cpuFreqKhz >= 0) {
        snprintf(freqBuf, sizeof(freqBuf), "%d", sample->cpuFreqKhz);
    } else {
        snprintf(freqBuf, sizeof(freqBuf), "na");
    }

    const char *govStr = (sample->governor[0] != '\0') ? sample->governor : "na";

    char cpu1Buf[16];
    if (sample->cpu1Online >= 0) {
        snprintf(cpu1Buf, sizeof(cpu1Buf), "%d", sample->cpu1Online);
    } else {
        snprintf(cpu1Buf, sizeof(cpu1Buf), "na");
    }

    char pwmBuf[16];
    if (sample->pwmDutyCycle >= 0) {
        snprintf(pwmBuf, sizeof(pwmBuf), "%d", sample->pwmDutyCycle);
    } else {
        snprintf(pwmBuf, sizeof(pwmBuf), "na");
    }

    char batBuf[16];
    if (sample->batteryPct >= 500) {
        snprintf(batBuf, sizeof(batBuf), "CHG");
    } else if (sample->batteryPct >= 0) {
        snprintf(batBuf, sizeof(batBuf), "%d%%", sample->batteryPct);
    } else {
        snprintf(batBuf, sizeof(batBuf), "na");
    }

    char cpuBuf[24];
    if (sample->cpuPercentTenths >= 0) {
        snprintf(cpuBuf, sizeof(cpuBuf), "%d.%d%%",
                 sample->cpuPercentTenths / 10, sample->cpuPercentTenths % 10);
    } else {
        snprintf(cpuBuf, sizeof(cpuBuf), "na");
    }

    int written = snprintf(
        out, outSize,
        "t=%lu scr=%s state=%s freq=%s gov=%s cpu1=%s pwm=%s bat=%s cpu=%s ticks=%llu irqs=%llu irqs_s=%lu.%lu",
        sample->monotonicSec,
        scrStr,
        stateStr,
        freqBuf,
        govStr,
        cpu1Buf,
        pwmBuf,
        batBuf,
        cpuBuf,
        sample->procTickDelta,
        sample->irqDelta,
        sample->irqsPerSecTenths / 10UL,
        sample->irqsPerSecTenths % 10UL);

    if (written < 0) {
        out[0] = '\0';
        return 0;
    }
    if ((size_t) written >= outSize) {
        return outSize - 1;
    }
    return (size_t) written;
}

static void pt_ensureLogDir(void) {
    char dirPath[512];
    hal_path(dirPath, sizeof(dirPath), ".tmp_update");
    (void) mkdir(dirPath, 0777);
    hal_path(dirPath, sizeof(dirPath), ".tmp_update/logs");
    (void) mkdir(dirPath, 0777);
}

void power_telemetry_shutdown(void) {
    pt_enabled = false;
    pt_hasBaseline = false;
    pt_lastSampleMs = 0;
    pt_lastProcTicks = 0;
    pt_hasProcBaseline = false;
    pt_lastIrqs = 0;
    pt_lastIrqCpuCols = -1;
    pt_hasIrqBaseline = false;
    pt_logPath[0] = '\0';
}

void power_telemetry_init(void) {
    power_telemetry_shutdown();

    char flagPath[512];
    hal_path(flagPath, sizeof(flagPath), ".tmp_update/config/.powerlog");
    if (access(flagPath, F_OK) != 0) {
        return;
    }

    hal_path(pt_logPath, sizeof(pt_logPath), ".tmp_update/logs/power.log");
    pt_ensureLogDir();

    long hz = sysconf(_SC_CLK_TCK);
    pt_ticksPerSec = (hz > 0) ? hz : 100;

    pt_lastSampleMs = time_monotonicMs();
    pt_hasProcBaseline = pt_readProcSelfTicks(&pt_lastProcTicks);
    pt_hasIrqBaseline = pt_readProcInterrupts(&pt_lastIrqs, &pt_lastIrqCpuCols);
    pt_hasBaseline = true;
    pt_enabled = true;
}

bool power_telemetry_isEnabled(void) {
    return pt_enabled;
}

void power_telemetry_tick(bool screenOn, PowerPlayState playState, int batteryPct) {
    if (!pt_enabled) {
        return;
    }

    unsigned long nowMs = time_monotonicMs();
    if (pt_hasBaseline && (nowMs - pt_lastSampleMs) < POWER_TELEMETRY_INTERVAL_MS) {
        return;
    }

    unsigned long elapsedMs = pt_hasBaseline ? (nowMs - pt_lastSampleMs) : 0UL;
    pt_lastSampleMs = nowMs;

    PowerTelemetrySample sample;
    memset(&sample, 0, sizeof(sample));
    sample.monotonicSec = nowMs / 1000UL;
    sample.screenOn = screenOn;
    sample.playState = playState;
    sample.cpuFreqKhz = pt_readCpuFreqKhz();
    pt_readGovernor(sample.governor, sizeof(sample.governor));
    sample.cpu1Online = pt_readCpu1Online();
    sample.pwmDutyCycle = pt_readPwmDutyCycle();
    sample.batteryPct = batteryPct;
    sample.cpuPercentTenths = -1;
    sample.procTickDelta = 0ULL;
    sample.irqDelta = 0ULL;
    sample.irqsPerSecTenths = 0UL;

    unsigned long long curProcTicks = 0ULL;
    if (pt_readProcSelfTicks(&curProcTicks)) {
        if (pt_hasProcBaseline && curProcTicks >= pt_lastProcTicks && elapsedMs > 0UL) {
            sample.procTickDelta = curProcTicks - pt_lastProcTicks;
            sample.cpuPercentTenths =
                power_telemetry_calcCpuTenths(sample.procTickDelta, elapsedMs, pt_ticksPerSec);
        }
        pt_lastProcTicks = curProcTicks;
        pt_hasProcBaseline = true;
    }

    unsigned long long curIrqs = 0ULL;
    int curCpuCols = -1;
    if (pt_readProcInterrupts(&curIrqs, &curCpuCols)) {
        if (pt_hasIrqBaseline &&
            curCpuCols == pt_lastIrqCpuCols &&
            curIrqs >= pt_lastIrqs &&
            elapsedMs > 0UL) {
            sample.irqDelta = curIrqs - pt_lastIrqs;
            sample.irqsPerSecTenths =
                (unsigned long) ((sample.irqDelta * 10000ULL + (elapsedMs / 2ULL)) / elapsedMs);
        }
        pt_lastIrqs = curIrqs;
        pt_lastIrqCpuCols = curCpuCols;
        pt_hasIrqBaseline = true;
    }

    pt_hasBaseline = true;

    char line[256];
    size_t lineLen = power_telemetry_formatLine(&sample, line, sizeof(line));
    if (lineLen == 0 || pt_logPath[0] == '\0') {
        return;
    }

    FILE *fp = fopen(pt_logPath, "a");
    if (fp != NULL) {
        fprintf(fp, "%s\n", line);
        fflush(fp);
        fclose(fp);
    }
}
