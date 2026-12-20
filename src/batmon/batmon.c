#include "batmon.h"
#include "system/device_model.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    getDeviceModel();
    FILE *fp;
    int old_percentage = -1, current_percentage = -1, warn_at = 15;

    atexit(cleanup);
    signal(SIGINT, sigHandler);
    signal(SIGTERM, sigHandler);
    signal(SIGSTOP, sigHandler);
    signal(SIGCONT, sigHandler);

    // Do NOT open/mmap /dev/fb0 up front; batmon initializes display lazily
    // only if batteryWarning_show() is actually triggered.

    int ticks = CHECK_BATTERY_TIMEOUT_S;
    bool is_charging = false;
    config_get("battery/warnAt", CONFIG_INT, &warn_at);

    while (!quit) {
        if (battery_isCharging()) {
            if (!is_charging) {
                if (HAS_AXP()) {
                    current_percentage = getBatPercMMP();
                } else {
                    current_percentage = 500;
                    saveFakeAxpResult(current_percentage);
                }
                is_charging = true;
                ticks = 0;
            }
        }
        else if (is_charging) {
            is_charging = false;
            if (DEVICE_ID == MIYOO283) {
                adc_value_g = updateADCValue(0);
                current_percentage = batteryPercentage(adc_value_g);
                saveFakeAxpResult(current_percentage);
            }
            else if (HAS_AXP()) {
                current_percentage = getBatPercMMP();
            }
            ticks = 0;
            printf_debug(
                "charging stopped: suspended = %d, perc = %d, warn = %d\n",
                is_suspended, current_percentage, warn_at);
        }

        bool low_battery = (!is_charging && current_percentage >= 0 &&
                            current_percentage <= warn_at) ||
                           adcthread_active;
        int poll_interval_s = (is_charging || low_battery)
                                  ? CHECK_BATTERY_FAST_S
                                  : CHECK_BATTERY_TIMEOUT_S;

        if (!is_suspended) {
            if (ticks >= poll_interval_s) {
                if (DEVICE_ID == MIYOO283) {
                    adc_value_g = updateADCValue(adc_value_g);
                    current_percentage = batteryPercentage(adc_value_g);
                }
                else if (HAS_AXP()) {
                    current_percentage = getBatPercMMP();
                }
                printf_debug(
                    "battery check: suspended = %d, perc = %d, warn = %d\n",
                    is_suspended, current_percentage, warn_at);
                ticks = 0;

                // Re-evaluate low-battery state with the freshly read percentage
                low_battery = (!is_charging && current_percentage >= 0 &&
                               current_percentage <= warn_at) ||
                              adcthread_active;
                poll_interval_s = (is_charging || low_battery)
                                      ? CHECK_BATTERY_FAST_S
                                      : CHECK_BATTERY_TIMEOUT_S;
            }

            if (current_percentage != old_percentage) {
                printf_debug(
                    "saving percBat: suspended = %d, perc = %d, warn = %d\n",
                    is_suspended, current_percentage, warn_at);
                old_percentage = current_percentage;
                file_put_sync(fp, "/tmp/percBat", "%d", current_percentage);
                if (DEVICE_ID == MIYOO283) {
                    saveFakeAxpResult(current_percentage);
                }
            }
        }
        else {
            ticks = 0;
        }

        ticks += poll_interval_s;
        sleep((unsigned int)poll_interval_s);
    }

    return EXIT_SUCCESS;
}

static void sigHandler(int sig)
{
    switch (sig) {
    case SIGINT:
    case SIGTERM:
        quit = true;
        msleep_interrupt = 1;
        break;
    case SIGSTOP:
        is_suspended = true;
        break;
    case SIGCONT:
        if (DEVICE_ID == MIYOO283) {
            adc_value_g = updateADCValue(0);
        }
        is_suspended = false;
        break;
    default:
        break;
    }
}

void cleanup(void)
{
    batteryWarning_hide();
    remove("/tmp/percBat");
    if (batmon_display_initialized) {
        display_free();
        batmon_display_initialized = false;
    }
    if (sar_fd >= 0) {
        close(sar_fd);
        sar_fd = -1;
    }
}

void saveAxpResult(int percentage, int voltage_mv, int current_ma, int charging)
{
    FILE *fp = fopen("/tmp/.axp_result", "w+");
    if (fp != NULL) {
        fprintf(fp,
                "{\"battery\":%d, \"voltage\":%d, \"current_ma\":%d, \"charging\":%d}",
                percentage, voltage_mv, current_ma, charging);
        fflush(fp);
        fsync(fileno(fp));
        fclose(fp);
    }
}

void saveFakeAxpResult(int current_percentage)
{
    saveAxpResult(current_percentage, adc_value_g, 0,
                  current_percentage == 500 ? 3 : 0);
}

int updateADCValue(int value)
{
    if (battery_isCharging())
        return 100;

    if (sar_fd < 0) {
        sar_fd = open("/dev/sar", O_WRONLY);
        if (sar_fd >= 0) {
            ioctl(sar_fd, IOCTL_SAR_INIT, NULL);
        }
    }
    if (sar_fd < 0) {
        return value;
    }

    static SAR_ADC_CONFIG_READ adcConfig;
    ioctl(sar_fd, IOCTL_SAR_SET_CHANNEL_READ_VALUE, &adcConfig);

    if (value <= 100)
        value = adcConfig.adc_value;
    else if (adcConfig.adc_value > value)
        value++;
    else if (adcConfig.adc_value < value)
        value--;

    return value;
}

int getBatPercMMP(void)
{
    // Zero-fork calibrated 1S LiPo gauge using AXP223 12-bit VBAT (0x78/0x79)
    // and discharge current (0x7C/0x7D) ADCs + IR-drop OCV compensation.
    // Raw AXP223 reg 0xB9 (and stock axp_test) are uncalibrated on MMP (354).
    static int smoothed_pct = -1;
    static int up_streak = 0;
    static bool was_charging = false;

    int r78 = axp_read(0x78);
    int r79 = axp_read(0x79);
    int r7c = axp_read(0x7C);
    int r7d = axp_read(0x7D);
    int status = axp_read(0x00);

    if (r78 >= 0 && r79 >= 0 && r7c >= 0 && r7d >= 0 && status >= 0) {
        int vbat_raw12 = ((r78 << 4) | (r79 & 0x0F));
        int vbat_mv = (vbat_raw12 * 11) / 10;

        if (vbat_mv >= 2500 && vbat_mv <= 5000) {
            int idis_raw12 = ((r7c << 4) | (r7d & 0x0F));
            int idis_ma = idis_raw12 / 2;
            bool charging = (status & 0x04) != 0;

            int ocv_mv = charging ? (vbat_mv - 80)
                                  : (vbat_mv + (idis_ma * 150) / 1000);
            int raw_pct = batmon_lipoMvToPercent(ocv_mv);

            if (smoothed_pct < 0) {
                smoothed_pct = raw_pct;
                up_streak = 0;
            } else if (charging) {
                if (raw_pct > smoothed_pct) {
                    int diff = raw_pct - smoothed_pct;
                    smoothed_pct += (diff > 2) ? 2 : diff;
                } else if (raw_pct < smoothed_pct && was_charging) {
                    int diff = smoothed_pct - raw_pct;
                    smoothed_pct -= (diff > 1) ? 1 : diff;
                }
                up_streak = 0;
            } else {
                if (raw_pct < smoothed_pct) {
                    int diff = smoothed_pct - raw_pct;
                    smoothed_pct -= (diff > 2) ? 2 : diff;
                    up_streak = 0;
                } else if (raw_pct >= smoothed_pct + 5) {
                    up_streak++;
                    if (up_streak >= 2) {
                        smoothed_pct += 1;
                        up_streak = 0;
                    }
                } else {
                    up_streak = 0;
                }
            }

            if (smoothed_pct < 0) smoothed_pct = 0;
            if (smoothed_pct > 100) smoothed_pct = 100;
            was_charging = charging;

            saveAxpResult(smoothed_pct, vbat_mv, idis_ma, charging ? 3 : 0);
            return smoothed_pct;
        }
    }

    // Fallback if I2C read fails or voltage is out of valid range
    char buf[100] = "";
    int battery_number = 0;

    int rc = system("cd /customer/app/ ; ./axp_test > /tmp/.axp_result");
    (void)rc;

    FILE *fp;
    file_get(fp, "/tmp/.axp_result", CONTENT_STR, buf);
    sscanf(buf, "{\"battery\":%d, \"voltage\":%*d, \"charging\":%*d}", &battery_number);

    return battery_number;
}

int batteryPercentage(int value)
{
    if (value == 100)
        return 500;
    if (value >= 578)
        return 100;
    if (value >= 528)
        return value - 478;
    if (value >= 512)
        return (int)(value * 2.125 - 1068);
    if (value >= 480)
        return (int)(value * 0.51613 - 243.742);
    return 0;
}

//
//    Draw Battery warning thread
//
static void *batteryWarning_thread(void *param)
{
    (void)param;
    while (1) {
        display_drawBatteryIcon(0x00FF0000, 15, 450, 10,
                                0x00FF0000); // draw red battery icon
        usleep(0x4000);
    }
    return 0;
}

void batteryWarning_show(void)
{
    if (adcthread_active)
        return;
    if (!batmon_display_initialized) {
        display_init();
        batmon_display_initialized = true;
    }
    if (fb_addr == NULL || fb_addr == MAP_FAILED)
        return;
    if (pthread_create(&adc_pt, NULL, batteryWarning_thread, NULL) == 0) {
        adcthread_active = true;
    }
}

void batteryWarning_hide(void)
{
    if (!adcthread_active)
        return;
    pthread_cancel(adc_pt);
    pthread_join(adc_pt, NULL);
    if (batmon_display_initialized && fb_addr != NULL && fb_addr != MAP_FAILED) {
        display_drawFrame(0); // erase red frame
    }
    adcthread_active = false;
}
