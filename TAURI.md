# Tauri 2 クライアント（Windows）

Web UI と Rust 製の HTTP / WebSocket プロキシを含む EXE です。WebView2 がない環境ではインストーラーが Evergreen Runtime を取得します。モデルと推論サービスは別途用意してください。

## ビルドと起動

Node.js 24.20 以降の 24.x、Rust 1.94 以降の MSVC ツールチェーン、Visual Studio C++ Build Tools、Windows SDK、WebView2 が必要です。依存バージョンは `package-lock.json` と `src-tauri/Cargo.lock` で固定しています。

```powershell
npm ci
npm run desktop:dev
npm run desktop:build
```

ページは `dist/`、EXE は `src-tauri/target/release/voice-changer-client.exe`、NSIS インストーラーは同じディレクトリの `bundle/nsis/` に出力されます。ブラウザー版の開発には Rust は不要です。

```powershell
.\voice-changer-client.exe
.\voice-changer-client.exe --offline
```

通常起動では毎回 `http://localhost:18888/` を有限時間で確認します。失敗した場合は
アドレス画面で再試行、または別の URL を入力できます。HTTP / HTTPS、IPv4 / IPv6、
ホスト名、LAN とベースパスに対応します。認証情報・query・fragment は受け付けません。
保存した手動 URL と `--backend` は入力欄の初期値です。既定の確認を省略しません。
画面用の loopback ポートは 21416 を優先し、使用中なら空きポートへ自動で切り替えます。
`--port` の指定は通常不要です。`--offline` は接続を行わない UI 診断用です。

Host が指定したポートへ直接接続する場合は、次のように起動します。

```powershell
.\voice-changer-client.exe --connect http://127.0.0.1:18888/
```

`--connect` は HTTP、127.0.0.1、明示したポート、ルートパスのみ受け付けます。
`--offline`、`--backend` とは併用できません。この起動だけ既定の探索を省略し、接続先を自動保存しません。
失敗時は同じポートに再試行できます。別の接続先を使う場合は URL を手動で変更して接続してください。

設定は既定で `%APPDATA%/io.github.yomihime.voicechanger.client/` に保存されます。
`--profile-dir <絶対パス>` を指定すると別のプロファイルで起動できます。
接続先とグローバル設定は スキーマ付きのネイティブプロファイルに保存します。旧 IndexedDB は保持し、
初回にネイティブ設定へ移行します。旧 21416 が他プロセスに占有されていても、専用 WebView の
ローカル応答から読み取り、占有プロセスへ接続しません。移行失敗時は元データを保持して
エラーを表示します。保存設定の削除は明示的な clear-site-data 操作で行います。

## デスクトップ機能

- HTTP、バイナリ WebSocket、AudioWorklet に対応します。ログウィンドウでは音声デバイスやショートカットを初期化しません。
- グローバルショートカットは初期設定では無効です。競合した場合は通知し、設定の更新に失敗すると元に戻します。
- メイン画面はアプリ内のページだけを表示します。外部リンクは許可された HTTPS のみ開けます。マイクの使用許可は WebView2 で確認します。
- メイン画面を閉じるとログウィンドウとプロキシが終了します。推論サービスは継続します。
- サイトデータを消去するとクライアントが終了し、次回起動前に WebView データを削除します。ショートカット設定は保持されます。

`/info` の実フィールドから旧 VCC を識別し、LegacyVccAdapter で制御します。2.x の
`/api/...` も維持します。機能ごとの対応状況は接続画面と無効化された操作の説明で確認できます。
Client Device はクライアント PC、Server Device はバックエンド PC のデバイスです。

### Client Device の音声を確認する

1. 音声設定で入力と、主出力またはモニターを選択します。ファイルを使うときは入力音声タイプを
   「ファイル」にして、音声ファイルを選びます。機器名が表示されないときは「一覧のみ更新」を試してください。
   「マイクを許可して更新」は既定のマイクを一時的に開き、取得したトラックをすぐに停止します。
   この確認で音声を記録・送信することはありません。
2. 開始ボタンを押し、準備が終わるまで待ちます。停止ボタンで準備も中断できます。
   入力・主出力・モニターの表示はアプリ内の音量調整後の RMS（dBFS）です。
   「—」は未測定または未選択、「< −90」は表示範囲未満です。Windows の音量や実際の聞こえ方は測定しません。
3. モニターの初期音量は 0 です。試聴するときは機器名を確認してから、モニター音量を少しずつ上げてください。
   主出力の音量はモニターに反映されません。設定値を自動的に変更することはありません。
4. 指定した出力が切断されると、その経路を消音します。別の出力が接続済みなら変換を続け、
   選択した機器の再接続を検出すると経路を再設定します。利用可能な経路がなくなった場合や
   入力・音声処理が中断した場合は停止します。機器を選び直し、サーバーとモデルを確認して再度開始してください。
   「システム既定」を選んだ経路だけがシステムの既定デバイスに追従します。

ローカル Host と Worker が対応している場合、48 kHz のモノラル音声はバイナリ WebSocket で送受信します。状態の購読は音声とは別の接続を使います。ほかの画面で変換中の場合は、その画面で停止してから開始してください。

旧 VCC の音声形式は `/test` の JSON、単一チャンネル little-endian Int16 の base64 です。
Float32 との変換はクライアント境界で一度だけ行い、履歴・resampling・SOLA は既存サーバーが
担当します。同じセッションへ HTTP と Socket.IO の音声を重複送信しません。
アップロードはクライアントが生成する独立リソース名を使い、クライアントのローカルパスを
サーバー上のパスとして扱いません。登録は安全な `/load_model_if_empty` 能力を持つ fork の
空の数値 slot に限定し、競合や失敗時の部分ファイルを保持します。能力のない旧 Server では
登録操作に理由を表示します。既存 `/load_model` の上書き動作は従来の呼び出しに従います。

## テスト

```powershell
npm test
cargo test --manifest-path src-tauri/Cargo.toml --locked
npm run test:desktop
```

`test:desktop` は独立したプロファイル、非表示の WebView2、模擬サーバー、合成音声を使います。マイクの使用を拒否し、アップロードにはモデルを含まないテストデータを使います。

- `TAURI_TEST_EXE` でテスト対象の EXE を指定できます。
- `TAURI_TEST_OUTPUT` はレポートとスクリーンショットの保存先です。既定は `.runtime/tauri-smoke/` です。
- `TAURI_TEST_SEND_KEYS=1` は対話型 Windows セッションでのキー送信を有効にします。既定では送信せず、登録と設定の保存、WebView へのイベント通知を確認します。

## HTTP 502 の切り分け

ネイティブ HTTP proxy が転送に失敗した場合は、`backend_transport` 応答に安全な `diagnostic` を追加します。
プロセス内の `request_id`、接続先設定の `generation`、`send` / `response_body`、分類、経過時間、
HTTP メソッド、固定の経路名、取得できた I/O 種別・OS コードを記録します。同じ情報を標準エラーへ
1行の JSON として出力します。応答ヘッダーを送信済みの本文エラーは標準エラーだけに記録します。
URL、query、認証ヘッダー、モデル名、音声・要求・応答の本文、元の例外文字列は記録しません。
通常起動の localhost:18888 探索と、手動接続後の障害を分けて確認してください。

```powershell
node tests/tauri-http-diagnostics.cjs
```

この Windows/WebView2 試験は独立 profile と `--deny-media` を使い、専用の HTTP テストサーバーで
接続再利用、切断、上流502、本文の途中切断、アイドル接続の失効、拒否接続を確認します。既定は GET / POST 各1,000回です。
`HTTP_TEST_REQUESTS` で回数、`TAURI_TEST_EXE` と `TAURI_TEST_OUTPUT` で候補と保存先を指定できます。
`HTTP_TEST_PACED_POSTS=1` は5 ms間隔の生成 POST 対照も追加します。
`VCC_TEST_URL` を明示した場合だけ、そのサービスへ追加で読み取り専用の `/info` を送り、
本文を保存せず件数・状態を集計します。マイク、Windows 音声、モデル推論は開始しません。
断続的な障害をこの短い試験で再現できなくても、根因が解決したことは意味しません。

関連資料　[Windows の準備](https://v2.tauri.app/start/prerequisites/)、
[Windows インストーラーと WebView2](https://v2.tauri.app/distribute/windows-installer/)。
