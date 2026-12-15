# Voice Changer Client

<img src="native/assets/voice-changer.png" width="96" height="96" alt="Voice Changer">

Windows 用の C++ ネイティブクライアントと、WebView2 を利用する Tauri 2 クライアントです。どちらも音声の変換には別途 [Voice Changer サーバー](https://github.com/yomihime/voice-changer) とモデルが必要です。モデル、推論サービス、Electron は同梱しません。

| 使い方 | 起動方法 | 詳細 |
| --- | --- | --- |
| C++ / WASAPI | <code>native\Start.bat</code> またはポータブル ZIP の EXE | [モデル管理、リアルタイム変換、録音・トレイ操作](native/README.md) |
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

ビルド時に CTest が実行されます。出力先は `build/native-x64/` です。設定と録音は実行ファイルの隣に保存されます。ソースを更新した場合は再ビルドしてください。親リポジトリでは `Start.bat` で両方の画面を開けます。個別に使う場合は `StartServer.bat` と `StartClient.bat` を実行します。

サーバーを画面から管理する場合は、親リポジトリの `StartServer.bat` を開き、ローカルモードでサービスを起動します。準備ができたら「打开客户端」を選びます。管理画面から起動すると、設定したポートがクライアントに渡されます。

初回セットアップでは [Hybrid](native/README.md#hybrid-を使う) が推奨されます。F0 付きの 48 kHz RVC v2 ONNX を使います。PTH モデルをそのまま使う場合は VCC（Legacy）または Official RVC を選んでください。

親リポジトリで `Build.bat -NativeOnly` を実行すると C++ 版のポータブル ZIP が生成されます。LAN 接続とサーバー側の実機入出力については[サーバー接続と音声デバイス](native/README.md#サーバー接続と音声デバイス)を参照してください。

### 最初に確認する設定

- 右上の歯車から表示言語（簡体字中国語・日本語・英語）、テーマ（システムに従う・ライト・ダーク）、ウィンドウを閉じるときの動作を選べます。設定は `config/client.json` に自動保存され、サーバー管理画面とは独立しています。
- F5 で接続を確認し、「モデル」でスロットを選んで F6 で適用します。RVC の Legacy を使う場合は、必要に応じて[スロットごとの埋め込み設定](native/README.md#埋め込みモデルを変更する)も変更できます。
- 通知領域に格納しても変換と録音は継続します。終了するにはトレイメニューを使います。ライセンスと動作環境は上部の ⓘ で確認できます。

## 1 台のサーバーを複数人で使う

C++ 版で F5 を押して接続を確認し、変声を停止した状態で画面下の「専用」を「共有」に切り替えます。同じ PC でもう一つ開く場合は「新しい共有ウィンドウ」を選びます。各ウィンドウで音声の入出力と音程を設定してから、変声またはファイル変換を開始してください。

- **Hybrid** では、サーバーが許可した範囲でモデルと推論設定を個別に選べます。別の PC から使う場合は HTTPS ペアリングに加えて LAN 共有の許可が必要です。
- **Legacy / Official** では、同じ PC で読み込み済みの CUDA 用 PTH モデルを共有できます。

接続は最大 5 件です。空きがあっても負荷が高いときは新たな変換を開始できません。[共有モードの手順と制限](native/README.md#shared-rvc) を確認してください。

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
