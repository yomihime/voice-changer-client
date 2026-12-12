# Voice Changer Client

Windows 用の C++ ネイティブクライアントと、WebView2 を利用する Tauri 2 クライアントです。どちらも音声の変換には別途 [Voice Changer サーバー](https://github.com/yomihime/voice-changer) とモデルが必要です。モデル、推論サービス、Electron は同梱しません。

| 使い方 | 起動方法 | 詳細 |
| --- | --- | --- |
| C++ / WASAPI | ローカルの Host を起動してから <code>native\Start.bat</code> | [モデル管理、リアルタイム変換、録音・トレイ操作](native/README.md) |
| Tauri 2 / WebView2 | <code>npm run desktop:dev</code> またはビルド済みの EXE | [起動オプション、接続と音声の設定](TAURI.md) |
| ブラウザーで開発 | <code>npm run dev</code> | [開発用サーバー](#ブラウザーで開発する) |

親リポジトリではこのリポジトリを <code>client/frontend</code> に配置します。親リポジトリのルートで次のコマンドを実行すると対応するバージョンを取得できます。

```bat
git submodule update --init client/frontend
```

## C++ 版を起動する

Windows x64 用の Visual Studio C++ Build Tools、Windows SDK、CMake、Ninja、Python 3.10 以上を用意します。初回は依存ソースを取得します。Node.js と Rust は不要です。

```bat
native\Build.bat
native\Start.bat
```

ビルド時に CTest が実行されます。出力先は `build/native-x64/` です。設定と録音は実行ファイルの隣に保存されます。ソースを更新した場合は再ビルドしてください。親リポジトリでは `StartServer.bat` → `StartClient.bat` の順に起動できます。

## ブラウザーで開発する

Node.js 24.20 以降の 24.x を使用します。

```sh
npm ci
npm run dev -- --backend http://127.0.0.1:18888/
```

開発サーバーはループバックでのみ待ち受けます。`http://127.0.0.1:21416/` を開いてください。`--backend` を省略すると未接続の画面を確認できます。変更後は再ビルドしてページを再読み込みします。プロキシは推論サービスを起動・停止しません。

```sh
npm run build
npm test
npm run test:browser
```

ブラウザーテストには Chrome または `CHROME_PATH` で指定した Chromium が必要です。

## ソース構成とライセンス

- `native/` は C++17 の GUI、CLI、音声処理とテストです。
- `src/` は Web UI、API と音声処理、`src-tauri/` は Windows 用デスクトップ機能です。[コード索引](CODE_INDEX.md) から各モジュールを参照できます。
- `public/` は静的リソースと第三者ライセンスです。`assets.json` が Web 版のビルド対象を定義します。
- `tools/` と `reference/v2.1.4-alpha/` は Web UI の出典と変換手順を確認するための資料です。通常のビルドには含めません。

Web UI は w-okada 氏の VCClient 2.1.4-alpha 配布物から復元・変更したコードです。原作者の TypeScript / TSX ソースとは異なります。出典、変更と第三者ライセンスは [NOTICE](NOTICE.md)、C++ 版の依存関係は [ビルドガイド](native/README.md#ビルドと検証) を確認してください。
