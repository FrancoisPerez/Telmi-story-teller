#!/bin/sh
sysdir=/mnt/SDCARD/.tmp_update
export LD_LIBRARY_PATH="/lib:/config/lib:$sysdir/lib"
export PATH="$sysdir/bin:$PATH"
export SDL_VIDEODRIVER=mmiyoo
export SDL_AUDIODRIVER=mmiyoo
export EGL_VIDEODRIVER=mmiyoo

logfile=$(basename "$0" .sh)
. $sysdir/script/log.sh

MODEL_MM=283
MODEL_MMF=285
MODEL_MMP=354
screen_resolution="640x480"

main() {
    # Set model ID based on hardware detection
    if [ -e /sys/devices/soc0/soc/soc:hall-mh248/hallvalue ] || [ -e /dev/input/event1 ]; then
        export DEVICE_ID=$MODEL_MMF
    elif axp 0 > /dev/null 2>&1; then
        export DEVICE_ID=$MODEL_MMP
    else
        export DEVICE_ID=$MODEL_MM
    fi
    echo -n "$DEVICE_ID" > /tmp/deviceModel

    touch /tmp/is_booting
    clear_logs

    init_system
    update_time

    # Remount passwd/group to add our own users
    mount -o bind $sysdir/config/passwd /etc/passwd
    mount -o bind $sysdir/config/group /etc/group

    # Start the battery monitor
    # batmon 2>&1 | tee -a "$sysdir/logs/Batmon.log" &
    batmon &

    # Check is charging
    if [ $DEVICE_ID -eq $MODEL_MM ]; then
        is_charging=$(cat /sys/devices/gpiochip0/gpio/gpio59/value)
    elif [ $DEVICE_ID -eq $MODEL_MMP ] || [ $DEVICE_ID -eq $MODEL_MMF ]; then
        axp_status="0x$(axp 0 | cut -d':' -f2)"
        is_charging=$([ $(($axp_status & 0x4)) -eq 4 ] && echo 1 || echo 0)
    fi

    # Show charging animation
    if [ $is_charging -eq 1 ]; then
        cd $sysdir
        chargingState
    fi

    cd $sysdir
    # Single-process fast boot: storyTeller renders bootScreen.png as frame 0
    # while scanning Stories/ in parallel (bootScreen binary still handles End/lowBat).

    # Init
    rm -f /tmp/.offOrder /tmp/.offOrder_done 2> /dev/null
    HOME=/mnt/SDCARD/Stories/

    mkdir -m 777 -p /mnt/SDCARD/Saves

    rm -rf /tmp/is_booting

    flash_telmi_logo

    start_power_xray
    launch_storyteller

    while true; do
        check_off_order "End"
    done
}

set_prev_state() {
    echo "$1" > /tmp/prev_state
}

clear_logs() {
    mkdir -p $sysdir/logs

    cd $sysdir/logs
    rm -f ./runtime.log 2> /dev/null
}

is_running() {
    process_name="$1"
    pgrep "$process_name" > /dev/null
}

get_info_value() {
    echo "$1" | grep "$2\b" | awk '{split($0,a,"="); print a[2]}' | awk -F'"' '{print $2}' | tr -d '\n'
}

flash_telmi_logo() {
    log "\n:: Flash Telmi Logo"

    # Beacon detection and logo name retrieving are done here, such that the actual flash script can also be called
    # during initial TelmiOS installation (as the beacon will be somewhere else, and there is no reboot extension)

    beaconfile="/mnt/SDCARD/Saves/.flashLogo" # "beacon" file (contains the logo name to be flashed, if file exists)
    rebootext=".reboot"  # optional "reboot" extension (indicates that a reboot is requested)

    log "Looking for a beacon at $beaconfile (with or without $rebootext extension)"

    # Check whether a "beacon" file exists (with or without reboot option), otherwise abort flashing
    if [ -f "$beaconfile" ]; then
        beacon="$beaconfile"
        reboot=0
    elif [ -f "$beaconfile$rebootext" ]; then
        beacon="$beaconfile$rebootext"
        reboot=1
    else  # Abort flashing if there is no "beacon" file
        log "No beacon detected. Abort."
        return
    fi

    logo=$(cat "$beacon")
    log "Beacon detected! Requested logo: $logo"
    rm -f "$beacon"  # The "beacon" file can now be safely deleted

    # Flashes the logo
    log "Running flashing script..."
    $sysdir/script/customlogo/flash_logo.sh "$logo" $reboot
    status=$?

    if [ $status -eq 0 ]; then  # flashing successful
        log "Flashing successful!"
    else  # flashing failed
        log "Flashing failed with status=$status"
    fi
}

start_power_xray() {
    if [ ! -f "$sysdir/config/.powerlog" ]; then
        return
    fi
    (
        sleep 90
        mkdir -p "$sysdir/logs"
        out="$sysdir/logs/hw_snapshot.txt"
        {
            echo "=== UPTIME & CPU ==="
            for f in \
                /proc/uptime \
                /sys/devices/system/cpu/online \
                /sys/devices/system/cpu/possible \
                /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq \
                /sys/devices/system/cpu/cpufreq/policy0/scaling_governor \
                /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq \
                /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq \
                /sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies
            do
                if [ -r "$f" ]; then
                    echo "$f: $(cat "$f" 2>/dev/null)"
                else
                    echo "$f: (unavailable)"
                fi
            done

            echo ""
            echo "=== PWM & DISPLAY ==="
            for f in \
                /sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/pwm0/enable \
                /sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/pwm0/duty_cycle \
                /sys/class/pwm/pwmchip0/pwm0/enable \
                /sys/class/pwm/pwmchip0/pwm0/duty_cycle \
                /sys/class/graphics/fb0/blank
            do
                if [ -r "$f" ]; then
                    echo "$f: $(cat "$f" 2>/dev/null)"
                else
                    echo "$f: (unavailable)"
                fi
            done

            echo ""
            echo "=== NETWORK & MODULES ==="
            echo "--- lsmod ---"
            lsmod 2>/dev/null
            echo "--- ifconfig -a ---"
            ifconfig -a 2>/dev/null
            echo "--- /sys/class/net ---"
            ls -la /sys/class/net 2>/dev/null

            echo ""
            echo "=== PROCESSES & TOP ==="
            echo "--- ps ---"
            ps 2>/dev/null
            echo "--- top -bn1 ---"
            top -bn1 2>/dev/null | head -n 30

            echo ""
            echo "=== CPU & IRQ 5-SECOND DELTA ==="
            echo "--- T0 /proc/stat ---"
            head -n 4 /proc/stat 2>/dev/null
            echo "--- T0 /proc/interrupts ---"
            cat /proc/interrupts 2>/dev/null
            sleep 5
            echo "--- T1 (+5s) /proc/stat ---"
            head -n 4 /proc/stat 2>/dev/null
            echo "--- T1 (+5s) /proc/interrupts ---"
            cat /proc/interrupts 2>/dev/null

            if [ "$DEVICE_ID" = "$MODEL_MMP" ] || [ "$DEVICE_ID" = "$MODEL_MMF" ]; then
                echo ""
                echo "=== AXP223 PMIC REGISTERS ==="
                for reg in 00 01 10 12 13 21 78 79 7A 7B 7C 7D 82 B9; do
                    echo "0x$reg: $($sysdir/bin/axp "$reg" 2>&1)"
                done
                echo "/tmp/.axp_result: $(cat /tmp/.axp_result 2>/dev/null)"
                echo "/tmp/percBat: $(cat /tmp/percBat 2>/dev/null)"
            fi

            echo ""
            echo "=== MI MODULES ==="
            echo "--- mi_disp0 ---"
            cat /proc/mi_modules/mi_disp/mi_disp0 2>/dev/null | head -n 40
            echo "--- mi_ao0 ---"
            cat /proc/mi_modules/mi_ao/mi_ao0 2>/dev/null | head -n 40
        } > "$out" 2>&1
        sync
    ) &
}

launch_storyteller() {
    log "\n:: Launch Story Teller"
    cd $sysdir
    if [ -f "$sysdir/config/.logging" ]; then
        storyTeller >> "$sysdir/logs/StoryTeller.log" 2>&1
        rc=$?
        log "storyTeller exited with code $rc"
    else
        storyTeller
    fi
    sync
}

check_off_order() {
    if [ -f /tmp/.offOrder ]; then
        if [ ! -f /tmp/.offOrder_done ]; then
            bootScreen "$1" &
            sleep 1 # Allow the bootScreen to be displayed
        fi
        shutdown
    fi
}

init_system() {
    log "\n:: Init system"

    load_settings

    # init_lcd
    cat /proc/ls
    sleep 0.25

    if [ $DEVICE_ID -eq $MODEL_MMP ] && [ -f $sysdir/config/.lcdvolt ]; then
        $sysdir/script/lcdvolt.sh 2> /dev/null
    fi

    brightness=$(/customer/app/jsonval brightness)
    brightness_raw=$(awk "BEGIN { print int(3 * exp(0.350656 * $brightness) + 0.5) }")
    log "brightness: $brightness -> $brightness_raw"

    # init backlight
    echo 0 > /sys/class/pwm/pwmchip0/export
    echo 800 > /sys/class/pwm/pwmchip0/pwm0/period
    echo $brightness_raw > /sys/class/pwm/pwmchip0/pwm0/duty_cycle
    echo 1 > /sys/class/pwm/pwmchip0/pwm0/enable

    get_screen_resolution
    disable_wifi &
}

disable_wifi() {
    killall -9 wpa_supplicant udhcpc 2> /dev/null
    if [ -d /sys/class/net/wlan0 ]; then
        ifconfig wlan0 down 2> /dev/null
    fi
    for mod in 8188fu 8821cs rtl8188fu usb_storage sd_mod ehci_hcd; do
        if grep -q "^${mod} " /proc/modules 2> /dev/null; then
            rmmod "$mod" 2> /dev/null
        fi
    done
}

load_settings() {
    system_settings="/mnt/SDCARD/.tmp_update/res/miyoo${DEVICE_ID}_system.json"
    # echo $system_settings > "/mnt/SDCARD/.tmp_update/logs/runtime.log"
    if [ -f "$system_settings" ]; then
        if [ ! -f /mnt/SDCARD/system.json ] || ! cmp -s "$system_settings" /mnt/SDCARD/system.json; then
            cp -f "$system_settings" /mnt/SDCARD/system.json
        fi
    fi

    # link /appconfigs/system.json to SD card
    rm -f /appconfigs/system.json
    ln -s /mnt/SDCARD/system.json /appconfigs/system.json

    if [ $DEVICE_ID -eq $MODEL_MM ]; then
        # init charger detection
        if [ ! -f /sys/devices/gpiochip0/gpio/gpio59/direction ]; then
            echo 59 > /sys/class/gpio/export
            echo in > /sys/devices/gpiochip0/gpio/gpio59/direction
        fi

        if [ $(/customer/app/jsonval vol) -ne 20 ] || [ $(/customer/app/jsonval mute) -ne 0 ]; then
            # Force volume and mute settings
            cat /mnt/SDCARD/system.json |
                sed 's/^\s*"vol":\s*[0-9][0-9]*/\t"vol":\t20/g' |
                sed 's/^\s*"mute":\s*[0-9][0-9]*/\t"mute":\t0/g' \
                    > temp
            mv -f temp /mnt/SDCARD/system.json
        fi
    fi
}

get_screen_resolution() {
    max_attempts=10
    attempt=0

    while [ "$attempt" -lt "$max_attempts" ]; do
        screen_resolution=$(grep 'Current TimingWidth=' /proc/mi_modules/fb/mi_fb0 | sed 's/Current TimingWidth=\([0-9]*\),TimingWidth=\([0-9]*\),.*/\1x\2/')
        if [ -n "$screen_resolution" ]; then
            break
        fi
        attempt=$((attempt + 1))
        sleep 0.1
    done

    if [ "$screen_resolution" = "752x560" ] && [ "$(/etc/fw_printenv miyoo_version | cut -d'=' -f2)" -ge "202310271401" ]; then
        touch /tmp/new_res_available
    else
        screen_resolution="640x480"
    fi

    echo -n "$screen_resolution" > /tmp/screen_resolution
}

update_time() {
    timepath=/mnt/SDCARD/Saves/CurrentProfile/saves/currentTime.txt
    currentTime=0
    # Load current time
    if [ -f $timepath ]; then
        currentTime=$(cat $timepath)
    fi
    date +%s -s @$currentTime

    #Add 4 hours to the current time
    hours=4
    if [ -f $sysdir/config/startup/addHours ]; then
        hours=$(cat $sysdir/config/startup/addHours)
    fi
    addTime=$(($hours * 3600))
    if [ ! -f $sysdir/config/.ntpState ]; then
        currentTime=$(($currentTime + $addTime))
    fi
    date +%s -s @$currentTime
}

kill_audio_servers() {
    $sysdir/script/stop_audioserver.sh
}

runifnecessary() {
    cnt=0
    #a=`ps | grep $1 | grep -v grep`
    a=$(pgrep $1)
    while [ "$a" == "" ] && [ $cnt -lt 8 ]; do
        log "try to run: $2"
        $2 $3 &
        sleep 0.5
        cnt=$(expr $cnt + 1)
        a=$(pgrep $1)
    done
}

check_timezone() {
    export TZ=$(cat "$sysdir/config/.tz")
}

if [ -f $sysdir/config/.logging ]; then
    main
else
    main 2>&1 > /dev/null
fi
