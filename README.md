<p align="center"><img src="https://dantsu.com/files/Telmi_1280.png" alt="TelmiOS Unleashed splash screen" /></p>

# TelmiOS Unleashed (`v1.10.4+unleashed`)

An enhanced, battery-optimized fork of [TelmiOS (`DantSu/Telmi-story-teller`)](https://github.com/DantSu/Telmi-story-teller) for **Miyoo Mini**, **Miyoo Mini Plus**, and **Miyoo Mini Flip**.

**Philosophy:** Keep TelmiOS's distraction-free, toddler-proof interface and **100% [Telmi Sync](https://telmi.fr/#download) / [STUdio](https://github.com/DantSu/studio) compatibility**, while adding deep battery optimizations, bug/crash/memory-leak fixes, and smart listening & parent quality-of-life improvements—with zero on-device settings bloat.

---

## Supported Devices Matrix

Every hardware-specific feature is runtime-guarded by `DEVICE_ID` and sysfs availability so the exact same build works cleanly across all 3 consoles:

| Feature | Miyoo Mini v1–v4 (`283`) | Miyoo Mini Plus (`354`) | Miyoo Mini Flip (`285`) |
|---|:---:|:---:|:---:|
| Blocking `poll` + CPU `powersave` + `cpu1` offline + PWM off | ✅ | ✅ | ✅ |
| Direct AXP I2C charging check (no 1s `popen` storm) | N/A (GPIO 59) | ✅ | ✅ |
| Hard-disable Wi-Fi radio / kernel modules at boot | N/A (no Wi-Fi) | ✅ | ✅ |
| Subtle tactile haptics (GPIO 48) | ✅ | ✅ | ✅ |
| USB-C headphone unplug auto-pause & volume cap (GPIO 45) | N/A (3.5mm HW) | N/A (3.5mm HW) | ✅ |
| Magnetic lid Hall sensor sleep/wake (MH248) | N/A | N/A | ✅ |
| Device system JSON defaults (`miyoo*_system.json`) | ✅ | ✅ | ✅ |

---

## What's New in Unleashed

### Battery & Performance (~2.5×–3.2× screen-off playback runtime)
- **Zero busy-wait CPU loop:** Replaced `poll(fds, 1, 0)` (which pegged 1 core at 100% @ 1.2 GHz) with blocking `poll(fds, 1, 20/50ms)` (instant `<1ms` keypress wakeup).
- **Screen-off deep powersave:** Automatically switches CPU governor to `powersave`, offlines `cpu1` (when supported), and disables backlight `pwm0/enable` while the display is off—restoring full speed on wake.
- **Idle SDL audio pause & 8192-sample buffer:** Pauses the SDL audio device whenever idle/finished/paused (outside mutexes, deadlock-free) and halves playback DMA wakeups (`4096` → `8192`).
- **No Wi-Fi or `batmon` drain:** Hard-disables `wpa_supplicant`/`wlan0`/`8188fu`/`8821cs` at boot, switches `batmon` to direct AXP I2C reads (eliminating 3,600 `popen` forks/hr) and 5s sleep intervals.
- **Faster UI, rendering & boot:**
  - **ARMv7 `-O2` + NEON SIMD + Dirty-Rect Rendering:** All Miyoo binaries compile with `-O2 -ftree-vectorize -ffunction-sections -fdata-sections -Wl,--gc-sections` (up from `-O0` upstream), ARM NEON SIMD accelerates alpha pixel blending (`video_fillHLineAlpha`) and RGB565 thumbnail packing (`thumb_argbToRgb565`) 8 pixels at a time, and HUD/equalizer/aura ticks upload only the changed dirty rectangle via `SDL_UpdateTexture` (~10× less bandwidth).
  - **Single-process deferred fast boot:** `storyTeller` initializes only video + splash font to present Frame 0 `bootScreen.png` immediately, while loading the remaining 5 fonts, ALSA audio, `Stories/`/`Saves/` indexing, and orphan cache pruning in parallel, plus backgrounded Wi-Fi disable in `runtime.sh`.
  - **Self-cleaning thumbnail cache + Background Page N+1 Pre-Warming:** `.cache/thumbs/` stores pre-downscaled `171×128` RGB565/ARGB8888 raw thumbnails with trailing source paths (v2) so removed stories are auto-pruned on boot, while a low-priority worker silently pre-warms Page `N+1` thumbnails for instant page turns.
  - **Same-page tile & Music backdrop caching:** Moving within a 9-tile page only repaints the active tile border + footer; Music Player 1s ticks only repaint the progress bar + clock instead of re-rasterizing 10 TTF strings.
  - **180ms debounced `title.mp3` preview + persistent `mpg123_handle`:** Instant D-pad scrolling across 150+ stories without blocking on audio opens.
  - **O(log N) indexed `nodes.json` lookup:** Replaces linear linked-list scans on stage/action transitions for large multi-episode packs.
  - **64-slot surface LRU cache** + pure-integer area-averaging downscaling.

### Audio & Playback Polish
- **Smooth 150ms PCM fades** on play, pause, resume, seek, and shutdown (no speaker clicks/pops).
- **Silence-gated Smart Auto-Leveling (`audioAutoLevel`, enabled by default):** Keeps quiet podcasts and louder stories at a consistent cozy volume without pumping background hiss during pauses, feeding cleanly into the C¹ soft limiter.
- **Warm Night Mode Radio EQ (`nightModeWarmAudio`, enabled by default):** Gentle ~5.5 kHz 1-pole low-pass filter softens harsh sibilance at bedtime.
- **Real-time Voice-Reactive Equalizer:** 3-band PCM energy meter drives the Play equalizer bars directly from the narrator's voice.
- **Per-story volume offsets** saved automatically in `Saves/Stories/.volumes/` (baseline restored on exit).
- **Night Mode & Headphone volume caps** (`audioVolumeMaxNightMode`, `audioVolumeMaxHeadphones`, 100% offline—no RTC required).
- **Sleep timers with smooth PCM fade-out** (`storySleepTimerMinutes`, `musicSleepTimerMinutes`, `sleepFadeSeconds`, `sleepTimerFinishEpisode`) + subtle `ZZZ Xm` countdown badge on the timeline + cancel on any unlocked keypress.
- **Opt-in PCM loudness boost & C¹ soft limiter** (`audioLoudnessBoost`) for quiet podcasts on the small speaker.
- **Smart 5s resume rewind** (`storyResumeRewindSeconds`) when reopening saved bookmarks.
- **Adaptive seek:** Rapid Left/Right taps smoothly escalate `±10s` → `±30s` → `±60s`.
- **Opt-in auto-next episode** (`storyAutoNextEpisode`) with season-end stop guard (`ok.index > 0`).

### Library, Navigation & Child-Friendliness
- **60fps Cozy Storybook Motion System (`uiAnimations`, enabled by default):**
  - **Board-Book Shelf & Dynamic Cover Aura:** 10px rounded cover cards with soft drop shadows (baked into the page cache = 0ms/frame), Apple TV-style ~5% focus card lift, high-contrast Telmi Gold inner border paired with a cover-sampled jewel-tone breathing outer aura that cross-fades between books (auto-settles to 0fps after 6s idle), iOS windowed page dots (`· • ● • ·`), and clean `...` title truncation.
  - **Spatial Transitions:** Boot-splash cross-fade, critically-damped iOS push/pop slides (25% outgoing parallax & soft dim), horizontal page/choice slides, vertical track slides matching Music Player's vertical list, and **iPadOS Book-Zoom** opening/closing stories & music albums with rounded-to-full corner morphing.
  - **Icon-First Feedback:** Circular golden progress rings during 3s `Menu` (Child Lock) and 1s `START`/`SELECT` (Clear Bookmark) holds, translucent top-center floating pills for category jumps & `±10s/30s/60s` adaptive seek, animated gold ★ pop on Favorite, playful 480ms **"Surprise Me!"** 4-cover card shuffle, and voice-reactive 3-bar equalizer next to Play while screen is awake.
  - **Silky Goodnight Shutdown & Cozy Bedtime:** 350ms gentle fade-to-black before backlight sleep, smooth 300ms cross-fade into `Screen_Off.png` + audio fade-out + fade-to-black on Power hold (staying 100% dark & silent on bedtime auto-sleep), smooth HUD bars with cap nudge & Child Lock wiggle, and zero idle battery penalty.
- **Fast browsing:** `L1`/`R1` jumps categories (Stories) or albums (Music); `L2`/`R2` jumps full 9-tile pages.
- **Favorites & Quick-Jumps (Story browser):**
  - `Menu + A` — Toggle ★ Favorite (persisted in `Saves/Stories/.favorites`, gold star badge on cover)
  - `Menu + B` — Jump to next ★ Favorite
  - `Menu + Y` — Jump to next ▶ In-Progress (bookmarked) story
  - `Menu + X` — "Surprise Me!" random story picker
- **Clear bookmark on device:** Hold `START` or `SELECT` for 1s on a bookmarked cover.
- **Remember last position & modes:** Remembers last browsed story (`Saves/Stories/.last`), Music Player repeat mode (`Saves/.music_state`), and optionally the Night Mode bedtime playlist (`nightModeRememberPlaylist`).
- **Auto-open & silent auto-lock:** Opt-in `autoOpenStories` on fresh boot + `autoLockDuringPlayback` (silently locks during screen-off playback, auto-unlocks on menu return without overriding manual locks).

### Reliability & Bug Fixes
- **Kid-proof atomic saves:** All `Saves/` writes (`.session`, `.favorites`, `.last`, `.volumes/*`, `.music_state`, `.nightmode_playlist`, story saves) and `json_save()` use write-to-`.tmp` + `fflush` + `fsync` + atomic `rename()`, preventing corrupt saves if power is cut mid-write.
- Fixed `cJSON_free(storyJson)` → `cJSON_Delete(storyJson)` (eliminating full `nodes.json` tree leaks on every story open) + freed all loaded session/parameter JSON trees.
- Fixed `time_wait()` debounce to use `CLOCK_MONOTONIC` instead of CPU `clock()`.
- Guarded `NULL` `opendir()`, `< 4`-char filename under-reads, and non-`Artist_Album_Track_Title.mp3` filenames in Music Player.
- Fixed `"500%"` battery display while charging (now shows `"CHG"`) and added critical-battery graceful save & shutdown (`lowBatteryShutdownPercent`, default `3%`).
- Added `fb_addr == NULL` guards in `display_save()` / `display_restore()`.

---

## Controls Quick Reference

| Context | Button | Action |
|---|---|---|
| Stories browser | `L1` / `R1` | Jump previous / next category |
| Stories browser | `L2` / `R2` | Jump previous / next 9-tile page |
| Stories browser | `Hold START/SELECT (1s)` | Clear saved bookmark on highlighted story |
| Stories browser | `Menu + A` | Star / unstar ★ Favorite |
| Stories browser | `Menu + B` | Jump to next ★ Favorite |
| Stories browser | `Menu + Y` | Jump to next ▶ In-Progress story |
| Stories browser | `Menu + X` | "Surprise Me!" random story |
| Music player / albums | `L1` / `R1` | Jump previous / next album |
| Music album grid | `L2` / `R2` | Jump previous / next 9-album page |
| Playback (Stories & Music) | `Left` / `Right` | Adaptive seek (`±10s` → `±30s` → `±60s` on rapid taps) |
| Anywhere | `Menu + L2/R2` or `Menu + Vol-/+` | Brightness down / up |
| Anywhere | `Hold Menu (3s)` | Toggle child lock (with tactile confirmation) |

---

## Configuration (`Saves/.parameters`)

All new parameters are backwards-compatible with Telmi Sync. Omit any key to use its default:

| Parameter | Type | Default | Description |
|---|---|---:|---|
| `audioVolumeMaxNightMode` | float (`0.0–1.0`) | disabled | Max volume cap while Night Mode is active. |
| `audioVolumeMaxHeadphones` | float (`0.0–1.0`) | disabled | Max volume cap when headphones are connected (Flip GPIO 45). |
| `audioLoudnessBoost` | bool | `false` | +3.8 dB PCM loudness boost with smooth C¹ soft limiter. |
| `audioAutoLevel` | bool | `true` | Silence-gated RMS auto-leveler (`0.65×–2.0×`) normalizing volume across stories/podcasts without pumping hiss during pauses. |
| `nightModeWarmAudio` | bool | `true` | Gentle ~5.5 kHz warm bedtime radio low-pass EQ during Night Mode playback. |
| `storySleepTimerMinutes` | int | `0` | Story / Night Mode sleep timer in minutes (`0` = disabled). |
| `musicSleepTimerMinutes` | int | `0` | Music Player sleep timer in minutes (`0` = disabled). |
| `sleepFadeSeconds` | int | `30` | Smooth PCM fade-out duration before sleep timer shutdown. |
| `sleepTimerFinishEpisode` | bool | `true` | Let current story stage finish before sleeping. |
| `storyResumeRewindSeconds` | int (`0–60`) | `5` | Seconds to rewind when resuming a saved story (`0` = disabled). |
| `storyAutoNextEpisode` | bool | `false` | Auto-advance linear episode packs (stops cleanly at season end). |
| `autoOpenStories` | bool | `false` | Skip launcher carousel on fresh boot and open Stories directly. |
| `autoLockDuringPlayback` | bool | `false` | Silently lock keys during screen-off playback; auto-unlock on menu. |
| `nightModeRememberPlaylist` | bool | `false` | Remember and preload the last Night Mode bedtime playlist. |
| `hapticFeedback` | bool | `true` | Subtle tactile vibration pulses on lock/unlock, favorite, clear save. |
| `uiAnimations` | bool | `true` | 60fps Storybook transitions, Book-Zoom, spring focus glide, and animated HUDs. |
| `lowBatteryShutdownPercent` | int (`0–20`) | `3` | Graceful save & shutdown threshold (`0` = disabled). |

---

## Building & Installing

### Updating an existing TelmiOS SD card
Extract `TelmiOS_v1.10.4+unleashed-update.zip` to the root of your FAT32 SD card (overwriting `.tmp_update/` and `autorun.inf`). Your `Stories/`, `Music/`, and `Saves/` folders remain untouched.

### Fresh SD card install
Extract `TelmiOS_v1.10.4+unleashed.zip` to the root of a FAT32-formatted SD card, then sync stories and music with [Telmi Sync](https://telmi.fr/#download).

### Building, Testing & Desktop Simulator
```bash
# Cross-compile Miyoo Mini ARM binaries & release zips
docker run --rm --platform linux/amd64 -v "$(pwd):/root/workspace" aemiii91/miyoomini-toolchain:latest bash -lc 'cd /root/workspace && make release'

# Run headless C unit tests directly against the modular .c sources (9 suites, -Wall -Wextra -Werror)
make test-unit

# Build & launch the Linux desktop SDL2 simulator (requires libsdl2*-dev + libmpg123-dev)
make sim
TELMI_SDCARD=/path/to/telmi-sdcard ./build_test/sim/storyTeller_sim
```
**Simulator keyboard controls:** Arrows (D-pad), `Enter`/`Z` (A), `B` (B), `X` (X), `Esc`/`Backspace`/`Y` (Y), `Space` (Start/Pause), `Tab` (Select), `M` (Menu), `Q`/`W` (L1/R1), `[`/`]` (L2/R2), `-`/`+` (Volume), `P` (Power).

---

## Credits
Built on [TelmiOS](https://github.com/DantSu/Telmi-story-teller) by [DantSu](https://telmi.fr) and the OnionOS / Miyoo Mini community.
