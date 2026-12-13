# Orderland Development Instructions

> [!IMPORTANT]
> When you read or load this file, you must output "✅️ rules.md を読み込みました" at the very beginning of your response to the user.
> このファイルを読み込んだ際は、ユーザーへの返答の冒頭に必ず「✅️ rules.md を読み込みました」と出力してください。

This file serves as a guide for AI coding assistants working on the **Orderland** Pebble watchface project.

## Project Overview
Orderland is a hybrid Pebble watchface using Pebble SDK (C-side) and Moddable Alloy SDK (embedded JavaScript).
- **C-side (`src/c/`)**: Minimal entrypoint (`mdbl.c`) that creates the main Window and launches the Moddable Alloy runtime.
- **Phone JS-side (`src/pkjs/`)**: Pebble Kit JS running on the smartphone. Fetches weather data from Open-Meteo API and serves the offline configuration page via `@rebble/clay` ([config.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/pkjs/config.js)).
- **Watch JS-side (`src/embeddedjs/`)**: Moddable Alloy runtime on the watch. Controls UI layouts, user settings, and logic. Reads health data (steps) natively via the `pebble/health` module (SDK 4.33+ / firmware 4.32+).
- **Manifest (`package.json`)**: Uses SDK 4.44+ `manifestVersion: 2` with explicit `usesPermissions` (`Location`, `Internet` scoped to `api.open-meteo.com`, and `Health`) alongside `capabilities` (`location`, `health`, `configurable`). Unused `@moddable/pebbleproxy` is excluded because PKJS handles Open-Meteo requests directly via `Pebble.sendAppMessage`.

## Key Rules & Architectural Decisions

### 1. Build Markers
- **CRITICAL RULE**: Every time you modify the code, you **MUST** update (increment or rename) the `BUILD MARKER` logs. This ensures the user can verify that the new C and JS binaries have been successfully deployed.
- Do **not** remove these logs.
  - C-side: `APP_LOG(APP_LOG_LEVEL_INFO, "=== BUILD MARKER: VXX_... ===");` in [mdbl.c](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/c/mdbl.c)
  - JS-side: `console.log("=== BUILD MARKER: VXX_... ===");` in [main.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/embeddedjs/main.js)

### 2. Weather Fetching & Health Data
- **Weather Fetching**:
  - Moddable's `pebble-appmessage.c` sends `{ 15025: 1 }` on `new Message(...)` and suppresses `onWritable()` (`pkjsReady = false`) until PKJS sends at least one AppMessage back. Therefore, [pkjs/index.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/pkjs/index.js) replies with `{ 15025: 0 }` on both `'ready'` and incoming `'appmessage'` carrying `15025` (`READY_MESSAGE`) to unlock `onWritable()`.
  - The Watch JS-side ([main.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/embeddedjs/main.js)) triggers `REQ_WEATHER` natively via `pebble/message` (`onWritable` / `write(weatherReqMap)`) whenever `needsWeather()` (`state.showWeather || state.weatherColorMode > 0`) is true: on initial `onWritable()`, on Bluetooth reconnect if a request is pending, and whenever the hour or date changes (or `needsWeather()` becomes true). Because Moddable's `xs_appmessage_write` clears `pm->writable` until `messageSent` fires `onWritable()` again, Watch JS immediately resets `messageWritable = false` after a successful `write()`. Reuses module-scoped `weatherReqMap` for zero per-minute allocations.
  - The Phone JS-side ([pkjs/index.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/pkjs/index.js)) intercepts `REQ_WEATHER`, checks the local cache, fetches location-based weather directly from Open-Meteo API (`timezone=auto`, 15s HTTP timeout, payload validation & `onerror`/`ontimeout`/HTTP error logging), and returns weather details to the watch JS-side. Open-Meteo is intentionally retained over SDK 4.44 phone-side weather plugins so Orderland keeps full 28-code WMO granularity for its 3-tier 10-color dot chart.
  - **Data Encoding**: To save JS and C-heap memory on the watch, hourly weather codes (0-27, with -1 for undefined) are NOT sent as JSON arrays or comma-separated strings. They are encoded as a single 24-character string using `String.fromCharCode(65 + code)`. The watch decodes this string at render time using `charCodeAt` (out-of-range/undefined `-1` resolves to `0x000`, drawing nothing for that column).
  - **Caching Constraint**: Weather responses are cached on the phone's `localStorage` for **within the same day & hour (`getDate()` + `getHours()`) AND within 60 minutes**, preventing redundant API calls on menu toggles while guaranteeing hourly `:00` transitions always fetch fresh data even if the previous fetch finished at `:00:03`.
- **Health Data (Native)**:
  - The Watch JS-side reads steps natively via `import Health from "pebble/health"` once per minute on `minutechange` (SDK 4.33+ / firmware 4.32+). No C-side polling, no phone relay, no `HEALTH_STEPS` message key, and no `health` event listener (avoiding wakeups on background heart-rate/movement events).
  - **Do NOT use `Health.metric.get("step count")`**: despite the docs it always returns 0 on real firmware (verified on-device). Steps must be read via a single `Health.metric.query` with a midnight-to-now range (`aggregation: "sum"`, `scope: "once"`), computing midnight arithmetically from the existing `Date` object to avoid extra `Date` allocations or overnight double-queries.
  - `readSteps()` in [main.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/embeddedjs/main.js) wraps the API in try/catch and falls back to 0 (e.g. emulator without faked health data, or Pebble Health disabled). Step queries are gated by `state.showSteps && (isStartup || timeChanged || stepsDirty)` so weather-only or theme-only updates within the same minute do not re-query Pebble Health.

### 3. Local Storage Behavior & User Settings (Clay)
- **Watch JS-side (`src/embeddedjs/main.js`)**:
  - `TEMP_MAX`, `TEMP_MIN`, `WEATHER_CODES`: Caches weather (in Celsius) to render it instantly on reload. Only written to `localStorage` when the received value differs from the current in-memory value. Steps and `designOffsets` are kept in RAM and never written to flash (`localStorage`) per minute, preventing Pebble's 8KB `SettingsFile` from filling up and compacting after a few hours.
  - `SETTINGS`: Compact 12-character ASCII string (`String.fromCharCode(65 + val)`, decoded via `charCodeAt(i) - 65`) sent from Phone JS under the single `CFG` AppMessage key. Colors are 6-bit integers (`0..63`) converted via `toColor()` (`rgb()`), avoiding `.split(",")`, `JSON`, and dynamic `#RRGGBB` string chunks on the watch's 8KB XS chunk heap.
- **Phone JS-side (`src/pkjs/index.js`, `src/pkjs/config.js`)**:
  - `LAST_WEATHER_TIME`, `LAST_WEATHER_PAYLOAD_V3`: Caches weather API payloads for 60 minutes.
  - `clay-settings`: Managed by `@rebble/clay` (`autoHandleEvents: false`; `webviewclosed` packs the 12 Clay settings into the single 12-character `CFG` string).

### 4. Layout & Assets
- Layout definitions reside in [layout.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/embeddedjs/emery/layout.js).
- Hour and minute digits use a single shared asset file to optimize memory usage: `large_digits_40.png` (4セット版、計40文字、各セット0〜9).
- **Single full-screen `Port` architecture (`WatchfacePortBehavior`)**: Instead of a `Container`, 19 `Content` instances, and 9 `Skin` instances (which consumed ~2,200 bytes of the fixed 8KB XS chunk heap and ~60 slots of the 512-slot XS heap), the entire watchface is rendered by a single full-screen Piu `Port` using `port.drawTexture(texture, color, x, y, sx, 0, w, h)` and `port.fillColor(color, x, y, w, h)` with 32-bit `rgb()` integer colors. Zero `Skin` or `Content` objects are allocated at startup or during runtime theme/weather color updates.
- The 24-hour weather dots and the current-hour indicator (`▼` top pointer + `2×2` vertical guide dots in unlit slots + `━` bottom underline bar) are drawn procedurally in the same `Port` (`WatchfacePortBehavior.onDraw`) using Pebble 64-color palette constants (`WEATHER_COLORS`, `WEATHER_DOT_PATTERNS`, `INDICATOR_COLOR`).
- Negative temperatures (`-99..99`) are rendered in `WatchfacePortBehavior` (`drawTemp`) with a procedural `-` bar (`port.fillColor`, `y = 177, h = 3`), trimmed `/` (`sx = 122, w = 8`), no leading zero on single-digit temps, and compact spacing (`gap = 1, minusW = 6`) when both values are `<= -10` so `small_digits.png` stays unchanged and `x` never overlaps minute digit `M1` (`x = 80`).
- Unused assets (`large_digits_0.png`, `large_digits_1.png`, `large_digits.png`, `weather_dots.png`, `indicator.png`) and legacy untracked helper files (`copy_images.py`, `misc/`, `test1.png`) have been removed, leaving only the 6 active assets registered in `manifest.json` (with enlarged `months.png`, `days.png`, and `date_digits.png` forming the 23px-tall date block centered at `y = 16..92` (`4px` row gap)).

## Memory & Performance Constraints

### 5. Memory Constraints & Freeze Prevention
- **Watch-side RAM, XS Chunk Heap (8KB), & XS Slot Heap (512 slots) limitation**: The app heap size on the watch is ~122KB total, while the PebbleOS Moddable host VM fixes the XS chunk heap at **8,192 bytes** (`creation.chunk.initial: 8192`) and the XS slot heap at **512 slots** (`creation.heap.initial: 512`). Setting the digit assets to 5 sets (50 variants) or 6 sets (60 variants) will cause C-heap exhaustion. Using a single full-screen `Port` (`WatchfacePortBehavior`) with `port.drawTexture` instead of `Container` + `Content` + `Skin` objects frees **~2,200 bytes of XS chunk heap** and **~60 XS slots** permanently, and eliminates `new Skin` allocations on hourly `WeatherColorMode` transitions.
- **Zero per-minute / per-hour heap leaks**:
  - In `onReadable()` ([main.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/embeddedjs/main.js)), values are extracted via `msg.get(...)` and `msg.clear(); msg = null;` is called immediately before `localStorage.setItem` or `onClockChanged` runs so the `Message` `Map` chunk/slots are released prior to redrawing.
  - `Message` is initialized with minimal buffer sizes (`input: 256, output: 64`), and `onClockChanged`, `readSteps`, and `getRandomOffsetForDigit` reuse module-scoped `clockEvent`, `stepQuery` (`{ metric, start, end, aggregation: "sum", scope: "once" }`), `weatherReqMap`, and `digits` objects plus a bitmask (`usedMask`), performing zero per-minute JS heap allocations. When `ShowWeather` is off, temperature conversion/clamping is skipped while `syncTimeColors` still runs for `WeatherColorMode`.
  - `designOffsets` is kept in RAM only (never written to `localStorage` every minute), preventing Pebble's 8KB log-structured `SettingsFile` from filling up and compacting after ~3.8 hours.
- **Differential rendering & reboot epoch-0 guard**: `onDisplaying` calls `this.onClockChanged` synchronously before the first frame is drawn so default `00:00` never flashes when returning from the menu. If the watch just rebooted and system time is still near Unix epoch (`now.getTime() < MIN_VALID_EPOCH_MS`, which would display `09:00 / 1/1` in JST), `onClockChanged` defers `isStartup` with a 1-second retry timer (up to 10s) while `layout.js` skips foreground draws (`s.hour < 0`) so fake `09:00, 1/1` never appears. `onClockChanged` checks `(minutes, hours, date)` (`!isStartup && !timeChanged && !weatherDirty`) before skipping duplicate callbacks. `TEMP_MAX`, `TEMP_MIN`, and `WEATHER_CODES` are only written to `localStorage` when their values actually changed.

### 6. Shuffling & Duplicate Elimination
- Same digits among the 4 positions (H1, H2, M1, M2) must display variations from different sets (indexes 0 to 3) without duplicate sets for the same digit value.
- A weighted random logic (`WEIGHTS = [0.43, 0.33, 0.23, 0.01]`) is applied to choose preferred sets (`getRandomOffsetForDigit`).

### 7. Logging Style Consistency
- JavaScript log outputs in [pkjs/index.js](file:///mnt/raid5/root/ghq/github.com/tbando/orderland/src/pkjs/index.js) must follow a consistent format:
  - Enclosed in single quotes `'pkjs: ...'`.
  - Begin with a capital letter and end with a period or exclamation mark.
  - Cached response messages must align:
    - Weather: `'pkjs: Skipping weather fetch. Using cached weather data (within 60 mins)'`

## Rule Maintenance & Evolution

### 8. Specification Tracking & Rule Synchronization
- When the configuration, asset counts, or architectural rules change, you **must** update this `rules.md` file immediately to reflect the new state.
- Keep the C-side build marker, JS-side build marker, `manifest.json` configurations, and `rules.md` in sync.

