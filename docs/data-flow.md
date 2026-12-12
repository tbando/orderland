# データフロー

## AppMessage キー

`package.json` の `messageKeys` で定義。Watch JS 層の `Message` インスタンスは
入力 256 byte / 出力 64 byte バッファで初期化される。

| キー | 方向 | 型 | 内容 |
|---|---|---|---|
| `REQ_WEATHER` | Watch JS → Phone | int8 (1) | 天気取得のリクエストフラグ |
| `TEMP_MAX` | Phone → Watch JS | int | 当日の最高気温 (℃、四捨五入) |
| `TEMP_MIN` | Phone → Watch JS | int | 当日の最低気温 (℃、四捨五入) |
| `WEATHER_CODES` | Phone → Watch JS | string (24 文字) | 1 時間ごとの天気コード。後述のエンコード方式 |
| `CFG` | Phone (Clay) → Watch JS | string (12 文字) | Clay 設定値 (`WEATHER_CODES` と同じく `String.fromCharCode(65 + val)` でエンコードした 12 文字: 6bit 色×6 + 設定値×6) |

歩数は AppMessage を経由しない (後述のネイティブ Health API で取得)。

## 天気コードのエンコード方式

Watch 側の JS ヒープ・C ヒープを節約するため、24 時間分の天気コード (0〜27、未定義時は -1) は
JSON 配列やカンマ区切り文字列ではなく、**1 コード = 1 文字の 24 文字文字列**として送る。

- エンコード (Phone 側): `String.fromCharCode(65 + code)` — コード 0 → `"A"`、25 → `"Z"`、26 → `"["`、27 → `"\\"`、未定義 (-1) → `"@"`
- デコード (Watch 側): 描画時に `charCodeAt(i) - 65` (未定義 `"-1"` は `WEATHER_DOT_PATTERNS[-1] || 0` により `0x000` となりその列は何も描画しない)
- Watch 側は起動時に 24 文字でない場合や未キャッシュ時は空文字 `""` に初期化し、受信するまで全列無表示とする

## 天気リクエストのスケジュールと PKJS ハンドシェイク (Watch JS 層 / PKJS)

`pebble/message` (`pebble-appmessage.c`) は初期化時に `{ 15025 (kPKJSReadyMessage): 1 }` を送信し、Phone 側 (PKJS) から 1 つ以上の AppMessage を受信するまで `pkjsReady = false` のまま `onWritable()` を発火しない仕様になっている。そのため `src/pkjs/index.js` では `ready` 発火時および `e.payload[15025]` 受信時に `{ 15025: 0 }` を返信してチャネルを有効化する (`pebble-appmessage.c` 側がキー `15025` を横取りするため `onReadable()` には渡らない)。

Watch 側は `onWritable` / `onSuspend` / `write` を用い、モジュールスコープの `weatherReqMap` (`new Map([["REQ_WEATHER", 1]])`) を再利用して送信する (`write()` 直後は Moddable C 側仕様に合わせて `messageWritable = false` に戻し、送信完了後の次回 `onWritable()` を待つ)。

| タイミング | 送信内容 |
|---|---|
| 起動後、PKJS とのハンドシェイク完了で `onWritable()` が発火した瞬間 | `REQ_WEATHER` |
| 毎時 0 分 (または日時変更・`ShowWeather` / `WeatherColorMode` 有効化時) | `REQ_WEATHER` |

- `needsWeather()` (`state.showWeather || state.weatherColorMode > 0`) が真の場合に送信し、`onSuspend` 中に発生した更新は `pendingWeatherReq = true` として保持され、次回の `onWritable()` (Bluetooth 再接続時) または `minutechange` で自動送信される
- `write()` 失敗時は `pendingWeatherReq` を維持し、次の機会に自動リトライする

## 歩数の取得 (Watch JS 層: ネイティブ Health API)

SDK 4.33 / firmware 4.32 以降で利用可能になった `pebble/health` モジュールを使い、
Watch JS 層が描画のたびに歩数を直接読む。C 層・Phone 層は一切関与しない。

```js
import Health from "pebble/health";
// 当日 0 時〜現在の合計を query で取得する
const steps = Health.metric.query({
  metric: "step count",
  start: midnight, end: now,
  aggregation: "sum", scope: "once"
});
```

- **`Health.metric.get("step count")` は使わない**: 公式ドキュメントは
  「当日の値を返す」としているが、実機 firmware では常に 0 を返した (実測で確認済み)。
  そのため当日 0 時〜現在の `Health.metric.query` (aggregation: sum) を使用する
- 0 時のタイムスタンプは既存の `Date` オブジェクトから算術計算で求め、毎分の `new Date()` 生成や夜間 (0 歩時) の 24 時間フォールバック二重クエリを行わない (`stepQuery` オブジェクトも `aggregation: "sum"`, `scope: "once"` 付きでモジュールスコープに固定して再利用)
- `main.js` の `readSteps()` が try/catch でラップし、取得失敗時
  (エミュレータで health データ未設定、モバイルアプリで Pebble Health 無効など) は 0 を返す
- `ShowSteps` が有効かつ起動時・時刻変更時 (`minutes` / `hours` / `date`)・`ShowSteps` 有効化直後 (`stepsDirty`) のみクエリを実行するため、同一分内の天気受信・設定変更時には再クエリしない (`"health"` イベントは心拍数サンプル等でも発火しバッテリーを消費するため購読しない)
- `package.json` の `capabilities` (`health`) および `manifestVersion: 2` の `usesPermissions` (`Health`) が宣言されている。モバイルアプリ側で
  Pebble Health が有効になっていることが前提

## 天気取得フロー (Phone JS 層: `pkjs/index.js`)

```
REQ_WEATHER 受信
  → キャッシュ判定: LAST_WEATHER_TIME から「60 分以内」かつ「同じ日・同じ時 (`getDate()` と `getHours()` が一致)」
      ├─ ヒット → LAST_WEATHER_PAYLOAD_V3 をパースしてそのまま Watch へ送信 (API を叩かない)
      └─ ミス  → navigator.geolocation.getCurrentPosition (timeout 15s, maximumAge 60s)
                   ├─ 成功 → その座標で取得
                   └─ 失敗 → デフォルト座標 (35.7126, 139.7800 = 東京) で取得
  → Open-Meteo API (https://api.open-meteo.com/v1/forecast, timeout 15s)
       パラメータ: daily=temperature_2m_max,temperature_2m_min
                  hourly=weather_code
                  timezone=auto / forecast_days=1
  → レスポンス構造・数値妥当性チェック (`onerror` / `ontimeout` / 非 2xx HTTP ステータス時はログ出力して中断)
  → WMO 天気コードを内部コード 0〜27 (未定義・欠損は -1) にマッピング → 24 文字固定にエンコード
  → { TEMP_MAX, TEMP_MIN, WEATHER_CODES } をキャッシュ保存 + Watch へ送信
```

日付または時刻 (時) が変わった場合は 60 分経過前 (例: `07:00:03` 取得 → `08:00:00` 要求 = 59 分 57 秒経過) でもキャッシュを使わず再取得する。
SDK 4.44 の Phone-Side Weather Plugin (`Pebble.subscribeToSource`) は Orderland の 3 段×10 色ドット表示に必要な 28 種の WMO コード粒度・当日 24 時間分データを提供しないため、引き続き Open-Meteo API を直接利用している。

### WMO コード → 内部コード対応

| WMO | 内部 | 天気 | | WMO | 内部 | 天気 |
|---|---|---|---|---|---|---|
| 0 | 0 | Clear sky | | 66 | 14 | Freezing Rain: Light |
| 1 | 1 | Mainly clear | | 67 | 15 | Freezing Rain: Heavy |
| 2 | 2 | Partly cloudy | | 71 | 16 | Snow fall: Slight |
| 3 | 3 | Overcast | | 73 | 17 | Snow fall: Moderate |
| 45 | 4 | Fog | | 75 | 18 | Snow fall: Heavy |
| 48 | 5 | Depositing rime fog | | 77 | 19 | Snow grains |
| 51 | 6 | Drizzle: Light | | 80 | 20 | Rain showers: Slight |
| 53 | 7 | Drizzle: Moderate | | 81 | 21 | Rain showers: Moderate |
| 55 | 8 | Drizzle: Dense | | 82 | 22 | Rain showers: Violent |
| 56 | 9 | Freezing Drizzle: Light | | 85 | 23 | Snow showers: Slight |
| 57 | 10 | Freezing Drizzle: Dense | | 86 | 24 | Snow showers: Heavy |
| 61 | 11 | Rain: Slight | | 95 / 97 | 25 | Thunderstorm (Slight / Moderate / Heavy) |
| 63 | 12 | Rain: Moderate | | 96 | 26 | Thunderstorm with slight hail |
| 65 | 13 | Rain: Heavy | | 99 | 27 | Thunderstorm with heavy hail |
| | | | | 未定義 | -1 | (その列は何も表示しない) |

## localStorage キー一覧

### Phone JS 層 (`pkjs/index.js`, `pkjs/config.js`)

| キー | 内容 | TTL |
|---|---|---|
| `LAST_WEATHER_TIME` | 最後に天気を取得した時刻 (epoch ms) | — |
| `LAST_WEATHER_PAYLOAD_V3` | 天気ペイロードの JSON キャッシュ | 60 分 かつ 同日 |
| `clay-settings` | `@rebble/clay` が自動管理する設定画面の保存値 | 永続 |

### Watch JS 層 (`embeddedjs/main.js`)

再起動直後でも前回値を即座に描画するためのキャッシュ。受信のたびに上書きされる。
歩数はネイティブ API で毎回読むためキャッシュしない。

| キー | 内容 |
|---|---|
| `TEMP_MAX` / `TEMP_MIN` | 最高・最低気温 (摂氏 ℃ で保持し、華氏設定時は描画時に換算) |
| `WEATHER_CODES` | 24 文字の天気コード文字列 |
| `SETTINGS` | ユーザー設定の 12 文字エンコード文字列 (`CFG` と同一形式) |
