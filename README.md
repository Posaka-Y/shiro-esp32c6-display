# 天気+時計ディスプレイ v2.1 — Waveshare ESP32-C6-LCD-1.47

172×320 LCD を**横向き（320×172ランドスケープ）**で使う天気+時計ファームウェア。
四隅の角丸Rを避けるためコンテンツは上下左右にマージンを取って配置。
v2.1の変更: セットアップQR表示、キャプティブポータル、位置の手動上書き、横向きレイアウト。

- **メイン画面**: 左に大きな時刻（HH:MM）・秒・日付、右に現在の気温・天気・最高/最低気温、湿度・風速
- **BOOT短押し**で画面切替: メイン → 天気詳細（今後6時間の時間別予報・降水確率）→ 時刻/情報詳細（日付・曜日・秒・NTP同期状態・Wi-Fi状態/IP/RSSI・位置・稼働時間）→ メイン
- 詳細画面は **10秒無操作でメイン画面に自動で戻る**
- **BOOT長押し（2秒以上）**: 保存済みWi-Fi設定を消去して再起動（セットアップからやり直し）

天気は Open-Meteo（APIキー不要）、位置は設定フォームで入力した緯度・経度を最優先し、
未入力なら IPジオロケーション（ip-api.com）で概算。IP判定が日本国外だった場合や
失敗時は名古屋（35.18, 136.91）にフォールバック。時刻は NTP（pool.ntp.org）、Asia/Tokyo。
天気は30分ごとに更新。表示は英語表記（自前5x7フォント＋7セグ風数字、外部素材なし）。

## 対象基板

- Waveshare **ESP32-C6-LCD-1.47**（タッチなし版）
- SoC: ESP32-C6FH8（実機確認済み、Flash 8MB。本ファームは4MB想定イメージで問題なし）
- LCD: ST7789、172×320、SPI。表示オフセット X=34、色反転あり
- ピン: MOSI=GPIO6 / SCLK=GPIO7 / CS=GPIO14 / DC=GPIO15 / RST=GPIO21 / BL=GPIO22
- BOOTボタン = GPIO9（押下でLow）、バックライト約40%（Waveshare推奨50%以下）

出典: https://docs.waveshare.com/ESP32-C6-LCD-1.47

## 書き込み（AndroidEspTools）

1. スマホに AndroidEspTools を入れる（GitHub: xerootg/AndroidEspTools のリリースAPK）
2. USB OTGケーブルで基板をスマホに接続
3. アプリの Device タブでポートに Connect（Monitorタブは開かない。開くと接続が移ってFlashできない）
4. Flash タブで **`firmware.bin`** を選び、オフセット **`0x0`**（Merged image）で Flash
   - ⚠️ オフセットが 0x10000 のままだと起動しない（v1で実際に踏んだ）。必ず 0x0
5. 書き込み後、基板が再起動してセットアップ画面になる

`firmware.bin` は bootloader(0x0) + partition table(0x8000) + app(0x10000) の結合イメージ。

- `firmware.bin` … 結合済み（推奨、1,266,096 bytes）
- `firmware-app.bin` … アプリ単体（1,200,560 bytes）。オフセット 0x10000 用（bootloader等が既に入っている場合のみ）

## 初回Wi-Fiセットアップ

1. 基板に「WI-FI SETUP」画面とQRコードが出る
2. スマホのカメラでQRを読み、**`Shiro-Setup`** に接続（パスワードなし）。
   QRが読めない場合はWi-Fi設定から手動で接続
3. キャプティブポータルで設定フォームが自動で開くはず。開かない場合は
   ブラウザで **`http://192.168.4.1`** を開く
4. 自宅Wi-FiのSSIDとパスワードを入力して「Save & Restart」
   （緯度・経度・都市名も任意で入力できる。下記「天気の場所が違うとき」参照）
5. 基板が再起動し、保存したWi-Fiに自動接続 → NTP同期 → 天気が表示される

設定はNVSに保存され、次回以降は自動接続。接続に失敗した場合は
（約50秒試行後）再びセットアップAPが立つ。Wi-Fiを変えたいときは BOOT長押しで消去。

注意: 2.4GHz帯のSSIDを使うこと（ESP32-C6は5GHz不可）。

## 天気の場所が違うとき（位置の直し方）

IPジオロケーションは回線によっては全然違う場所（国外判定など）になることがある。
その場合は緯度・経度を手動で上書きできる。入力した位置はNVSに保存され、
IPジオロケーションより優先される（BOOT長押しのWi-Fiリセットでも消えない）。

- **接続済みの場合**: 同じLANのスマホ/PCから **`http://<ESP32のIP>/`** を開く
  （IPは情報詳細画面に表示）。SSID・パスワードは空欄のまま、緯度・経度・都市名だけ
  入力して「Save & Restart」。
- **セットアップ時**: 上記フォームの緯度・経度欄に最初から入力してもよい。

緯度・経度は地図アプリで現在地を長押しすると出る数値をそのまま入れればよい
（例: 名古屋 35.18 / 136.91）。

## ビルド

PlatformIO + ESP-IDF 6.1.1 / esptool v5.4.0 でビルド成功済み。
RAM 47.6%（155,872 / 327,680 bytes）、Flash 38.1%（1,199,890 / 3,145,728 bytes、factoryパーティション3MB）。

```sh
pio run
esptool --chip esp32c6 merge-bin -o firmware.bin --flash-mode dio --flash-size 4MB --flash-freq 80m \
  0x0 .pio/build/esp32-c6/bootloader.bin \
  0x8000 .pio/build/esp32-c6/partitions.bin \
  0x10000 .pio/build/esp32-c6/firmware.bin
```

ソースは `src/main.c` + `src/qr_v3.h`（固定V3-M・バイトモードの自前QRエンコーダ。
espressif/qrcodeはPlatformIO環境でコンポーネント取得できなかったため同梱。
ホストで参照実装と行列一致・zxingデコード確認済み）。
横向き表示はパネル設定（gap 34,0）を変えずソフトウェア回転で実現しているため、
上下が逆だった場合は `src/main.c` の `LANDSCAPE_FLIP` を1にして再ビルド。
パーティションは `partitions.csv`（factory 3MB）。
ESP-IDF 6.1にはcJSONが同梱されないため、JSONは自前の軽量抽出でパースしている。

## 未検証点（正直に）

- v2は実機で動作確認済み（ただしIPジオロケーションがブラジル判定になる事例あり→v2.1で対策）。
- **v2.1は実機未テスト**: QR表示（実機画面での読み取り）、キャプティブポータルの自動表示、
  横向きレイアウトの向き（上下逆なら `LANDSCAPE_FLIP`）、角丸マージンの十分さ、
  位置上書き・LAN設定ページは未検証。
- QRコード自体はホスト検証済み（29×29モジュール、静粛域込み4px/モジュール=148px、
  zxingで `WIFI:T:nopass;S:Shiro-Setup;;` をデコード確認）。
