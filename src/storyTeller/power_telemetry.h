#ifndef STORYTELLER_POWER_TELEMETRY_H__
#define STORYTELLER_POWER_TELEMETRY_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define POWER_TELEMETRY_INTERVAL_MS 60000UL

typedef enum {
    POWER_PLAY_IDLE = 0,
    POWER_PLAY_PLAYING = 1,
    POWER_PLAY_PAUSED = 2
} PowerPlayState;

typedef struct {
    unsigned long monotonicSec;
    bool screenOn;
    PowerPlayState playState;
    int cpuFreqKhz;                 // -1 if unavailable
    char governor[32];              // "na" if unavailable
    int cpu1Online;                 // 0, 1, or -1 if unavailable
    int pwmDutyCycle;               // >= 0, or -1 if unavailable
    int batteryPct;                 // 0..100, 500 for charging, or -1 if unavailable
    int batteryVoltageMv;           // LiPo voltage in mV (e.g. 3850), or <= 0 if unavailable
    int batteryCurrentMa;           // Discharge current in mA (e.g. 181), or < 0 if unavailable
    int batteryPowerMw;             // Battery power in mW (e.g. 660), or < 0 if unavailable
    int cpuPercentTenths;           // process CPU% in tenths (e.g. 42 => 4.2%), -1 if unavailable
    unsigned long long procTickDelta;
    unsigned long long irqDelta;
    unsigned long irqsPerSecTenths; // wakeups/sec in tenths (e.g. 687 => 68.7)
} PowerTelemetrySample;

typedef struct {
    int sampleCount;
    uint32_t durationSec;
    int startBat;
    int endBat;
    float drainPctPerHr;
    uint32_t avgScreenOnFreqKhz;
    uint32_t avgScreenOffFreqKhz;
    float avgScreenOnIrqs;
    float avgScreenOffIrqs;
    int screenOnSamples;
    int screenOffSamples;
    int avgScreenOnMw;              // Average mW while screen ON, or 0 if unavailable
    int avgScreenOffMw;             // Average mW while screen OFF, or 0 if unavailable
} PowerTelemetrySummary;

// Checks once whether <SDCARD>/.tmp_update/config/.powerlog exists.
// Call once during startup after hal paths are configured.
void power_telemetry_init(void);

// Returns true iff opt-in telemetry is enabled.
bool power_telemetry_isEnabled(void);

// Disables telemetry and resets internal sampling baseline (for clean exit or unit tests).
void power_telemetry_shutdown(void);

// Fast-path periodic tick: if disabled, returns immediately in a single branch with zero syscalls.
// When enabled, samples every 60s (using time_monotonicMs()) and appends 1 concise KV line
// to <SDCARD>/.tmp_update/logs/power.log (flushed).
void power_telemetry_tick(bool screenOn, PowerPlayState playState, int batteryPct);

// Pure helper functions (directly testable in host unit tests):

// Parses a Linux /proc/<pid>/stat line and extracts utime + stime clock ticks.
// Safely handles comm names containing spaces or nested parentheses.
bool power_telemetry_parseProcStatTicks(const char *statLine, unsigned long long *outTicks);

// Sums all CPU interrupt counters from /proc/interrupts text, ignoring non-numeric descriptions.
unsigned long long power_telemetry_sumInterrupts(const char *interruptsText);

// Computes process CPU% in tenths (e.g. 125 => 12.5%) from tick delta, elapsed ms, and CLK_TCK.
// Returns -1 if elapsedMs == 0 or ticksPerSec <= 0.
int power_telemetry_calcCpuTenths(unsigned long long tickDelta,
                                  unsigned long elapsedMs,
                                  long ticksPerSec);

// Parses "voltage":<mV> from /tmp/.axp_result JSON text.
// Returns voltage in mV (> 0), or -1 if missing/invalid.
int power_telemetry_parseAxpVoltageMv(const char *axpJson);

// Parses "current_ma":<mA> from /tmp/.axp_result JSON text.
// Returns current in mA (>= 0), or -1 if missing/invalid.
int power_telemetry_parseAxpCurrentMa(const char *axpJson);

// Reads live battery voltage (mV), discharge current (mA), and power (mW).
// On PLATFORM_MIYOOMINI tries direct AXP223 I2C (/dev/i2c-1 addr 0x34),
// falling back to /tmp/.axp_result if I2C is unavailable.
// Outputs are set to -1 when unavailable. Returns true iff at least vbatMv was read.
bool power_telemetry_getLivePower(int *vbatMv, int *idisMa, int *powerMw);

// Formats a PowerTelemetrySample into a concise single-line KV string (no trailing newline).
// Returns number of bytes written (excluding NUL), or 0 on invalid arguments.
size_t power_telemetry_formatLine(const PowerTelemetrySample *sample,
                                  char *out,
                                  size_t outSize);

// Pure testable parser for power.log KV lines into aggregated summary stats.
// Returns true iff at least one valid sample line was parsed.
bool power_telemetry_parseLogText(const char *text, PowerTelemetrySummary *out);

// Reads <SDCARD>/.tmp_update/logs/power.log and aggregates into `out`.
bool power_telemetry_readSummary(PowerTelemetrySummary *out);

// Reads live CPU frequency (kHz, 0 if unavailable) and governor ("na" if unavailable).
void power_telemetry_getLiveCpu(uint32_t *curFreqKhz, char *govOut, size_t govSize);

// On-device flag controls:
// Creates/removes <SDCARD>/.tmp_update/config/.powerlog and updates runtime telemetry state immediately.
bool power_telemetry_setPowerLogEnabled(bool enabled);

// Checks/toggles <SDCARD>/.tmp_update/config/.logging.
bool power_telemetry_isLoggingEnabled(void);
bool power_telemetry_setLoggingEnabled(bool enabled);

#endif // STORYTELLER_POWER_TELEMETRY_H__
