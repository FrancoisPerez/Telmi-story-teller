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
    int cpuPercentTenths;           // process CPU% in tenths (e.g. 42 => 4.2%), -1 if unavailable
    unsigned long long procTickDelta;
    unsigned long long irqDelta;
    unsigned long irqsPerSecTenths; // wakeups/sec in tenths (e.g. 687 => 68.7)
} PowerTelemetrySample;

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

// Formats a PowerTelemetrySample into a concise single-line KV string (no trailing newline).
// Returns number of bytes written (excluding NUL), or 0 on invalid arguments.
size_t power_telemetry_formatLine(const PowerTelemetrySample *sample,
                                  char *out,
                                  size_t outSize);

#endif // STORYTELLER_POWER_TELEMETRY_H__
