#ifndef BATMON_LIPO_CURVE_H__
#define BATMON_LIPO_CURVE_H__

// Smooth piecewise-linear 1S LiPo OCV (mV) -> State-of-Charge (%) curve:
//   <=3400mV -> 0%, 3520 -> 5%, 3600 -> 15%, 3680 -> 30%, 3730 -> 45%,
//   3790 -> 60%, 3870 -> 75%, 3960 -> 88%, 4080 -> 97%, >=4150mV -> 100%.
static inline int batmon_lipoMvToPercent(int ocvMv)
{
    static const int kMv[]  = {3400, 3520, 3600, 3680, 3730, 3790, 3870, 3960, 4080, 4150};
    static const int kPct[] = {   0,    5,   15,   30,   45,   60,   75,   88,   97,  100};
    static const int kCount = (int)(sizeof(kMv) / sizeof(kMv[0]));

    if (ocvMv <= kMv[0]) {
        return kPct[0];
    }
    if (ocvMv >= kMv[kCount - 1]) {
        return kPct[kCount - 1];
    }
    for (int i = 0; i < kCount - 1; ++i) {
        if (ocvMv <= kMv[i + 1]) {
            int dMv = kMv[i + 1] - kMv[i];
            int dPct = kPct[i + 1] - kPct[i];
            return kPct[i] + ((ocvMv - kMv[i]) * dPct + (dMv / 2)) / dMv;
        }
    }
    return 100;
}

#endif // BATMON_LIPO_CURVE_H__

#ifndef BATMON_CURVE_ONLY
#ifndef ADC_H__
#define ADC_H__

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifdef PLATFORM_MIYOOMINI
#include "shmvar/shmvar.h"
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "system/battery.h"
#pragma GCC diagnostic pop
#include "system/display.h"
#include "system/system.h"
#include "utils/config.h"
#include "utils/file.h"
#include "utils/flags.h"
#include "utils/log.h"

#define CHECK_BATTERY_TIMEOUT_S 30 // s - normal on-battery poll interval
#define CHECK_BATTERY_FAST_S 10    // s - fast poll while charging or low-battery warning

// for reading battery
#define SARADC_IOC_MAGIC 'a'
#define IOCTL_SAR_INIT _IO(SARADC_IOC_MAGIC, 0)
#define IOCTL_SAR_SET_CHANNEL_READ_VALUE _IO(SARADC_IOC_MAGIC, 1)
typedef struct {
    int channel_value;
    int adc_value;
} SAR_ADC_CONFIG_READ;

static bool adcthread_active = false;
static bool batmon_display_initialized = false;
static pthread_t adc_pt;
static bool quit = false;
static int sar_fd = -1;
static int adc_value_g = 0;
static bool is_suspended = false;

static void sigHandler(int sig);
void cleanup(void);
void saveAxpResult(int percentage, int voltage_mv, int current_ma, int charging);
void saveFakeAxpResult(int current_percentage);
int updateADCValue(int);
int getBatPercMMP(void);
int batteryPercentage(int);
static void *batteryWarning_thread(void *param);
void batteryWarning_show(void);
void batteryWarning_hide(void);

#endif // ADC_H__
#endif // BATMON_CURVE_ONLY
