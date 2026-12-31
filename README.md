# Voice Changer Client

日本語 · [简体中文](README.zh-CN.md) · [English](README.en.md)

<img src="native/assets/voice-changer.png" width="96" alt="Voice Changer Client">

いつもの「もしもし」が、今日はちょっと違って聞こえるかも。

Windows でマイクの声を変えたり、WAV を変換して聴き比べたりできます。[Voice Changer Server](https://github.com/yomihime/voice-changer) は、手元の PC でも同じ LAN の別の PC でも大丈夫です。

**[Client ZIP をダウンロード](https://github.com/yomihime/voice-changer-client/releases/download/v1.1.0/voice-changer-native-1.1.0-windows-x64.zip)**　Windows x64 · [v1.1.0](https://github.com/yomihime/voice-changer-client/releases/tag/v1.1.0) · [Desktop 1.1.0](https://github.com/yomihime/voice-changer/releases/tag/v1.1.0)

![Client で音声機器、推論時間、バッファーの推移を確認](docs/images/live-ja.png)

## ヘッドホンをつけて、ちょっとお試し

1. `VoiceChangerNative.exe` を開き、F5 で接続を確認します。
2. 「モデル設定」で声を選び、F6 で適用します。初めてなら「モデル管理」で信頼できるモデルを追加してください。
3. 「リアルタイム変声」でマイクと主出力を選びます。モニターにヘッドホンを指定して、音量は小さめに。変声を始めたら、まずはひとこと、どうぞ。

信頼できる相手とだけ接続してください。外部から接続するには HTTPS とペアリングが必要です。接続コードを公開しないでください。リモート接続では登録済みの声を選べます。追加・編集・削除は Server と同じ PC からローカル接続で行います。

## 声の仕上がりを選ぶ

Client と Server を **1.1.0** にそろえると、Hybrid 1.20 で音色やプリセットを切り替えながら話せます。新しい声の準備中は、今の声が続きます。対応する RTX なら標準の RVC v2 PTH に TensorRT-RTX だけで始められます。PyTorch CUDA も入れたら「推論設定」で選んでみてください。

ゲームをしながらなら 200 ms から。音が途切れなければ 160 ms、120 ms と短くしてみてね。

Hybrid の RVC では、40 ms や 80 ms のブロックでもクロスフェードを 85 ms に保てます。

- 普段は「高品質」から。音が途切れたら「バランス」を試します。Beatrice の設定は別に保存されます。
- 友達と使うときは、変声を止めて「専用」から「共有」へ。対応する RVC の設定なら、それぞれの声や音の高さを選べます。
- 言語はシステムに合わせ、未対応なら日本語で開きます。手動で選んだ言語や配色は、次回もそのままです。
- 「遅延の内訳」では出力とモニターの待ち時間を別々に見られます。変声を止めて「速度を計測」を押すと、マイクを使わずに現在のモデルでブロック長の目安を調べられます。
- 「音声処理 → 出力エフェクト」ではゲーム・通話・配信向けの設定を選べます。初期設定はオフです。

マイクの雑音が気になるときは「音声処理」→「NVIDIA AFX」へ。「取得して開く」を押すと、対応するインストーラーを取得し、署名を確認してから開きます。利用条件はインストーラーでご確認ください。自動判定できない場合は [NVIDIA の配布ページ](https://www.nvidia.com/en-us/geforce/broadcasting/broadcast-sdk/resources/) から選べます。インストール後に Client を再起動したら、まずは「入力のみ」、16 kHz、75% からどうぞ。入出力の併用は遅延が増え、小さな声が消えやすくなるのでおすすめしません。

変声を止めてから、いつもの「標準」、息づかいを残したいときの「ささやき」、雑音が多いときの「強力除去」から選べます。「ささやき」は声に重なるキーボードやマウスの音も少し抑えます。「入力のみ」でお使いください。

[ランタイムの選び方](https://github.com/yomihime/voice-changer/blob/master/docs/hybrid.md#runtime) · [モデル・録音・設定](native/README.md) · [Tauri 版](TAURI.md) · [ソースからのビルド](BUILD.md)

## 出典とライセンス

Windows 用の C++ クライアントは [如月怜 (yomihime)](https://github.com/yomihime) が開発・保守しています。w-okada 氏の [VCClient](https://github.com/w-okada/voice-changer) に由来する Web UI と Tauri 版の出典は [NOTICE](NOTICE.md) にまとめました。 復元した Web UI は上流の TypeScript / TSX ソースとは異なります。C++ 版の依存関係は [ビルドガイド](native/reference.md#ビルドと検証) をご覧ください。

[困ったとき](https://github.com/yomihime/voice-changer/blob/master/docs/faq.md) · [配布物の選び方](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.md)

[使い方](https://github.com/yomihime/voice-changer/blob/master/docs/README.md) · [声の通り道](https://github.com/yomihime/voice-changer/blob/master/docs/architecture.md)
