# Voice Changer Client

日本語 · [简体中文](README.zh-CN.md) · [English](README.en.md)

<img src="native/assets/voice-changer.png" width="96" alt="Voice Changer Client">

Windows でマイクや WAV の声を変えられます。音声の変換には [Voice Changer Server](https://github.com/yomihime/voice-changer) とモデルが必要です。

## はじめに

![Client で音声機器、推論時間、バッファーの推移を確認](docs/images/live-ja.png)

1. サーバーを起動してから、展開したフォルダーの `VoiceChangerNative.exe` を開きます。
2. 「モデル設定」で声を選び、F6 で適用します。初回は「モデル管理」からモデルを追加します。
3. 「リアルタイム変声」でマイクと出力を選び、開始します。録音する前に、モニターで声を確認できます。

LAN 経由では登録済みの声を選べます。モデルの追加・編集・削除は、サーバーと同じ PC で Client をローカル接続して行ってください。

[モデル・録音・設定](native/README.md) · [Tauri 版](TAURI.md) · [ソースからのビルド](BUILD.md)

表示言語はシステムに従い、非対応の場合は日本語になります。設定での選択は自動保存されます。[Hybrid](https://github.com/yomihime/voice-changer-hybrid) では RVC と Beatrice ONNX が使えます。

## 出典とライセンス

Web UI は w-okada 氏の VCClient 2.1.4-alpha 配布物から復元・変更したコードです。原作者の TypeScript / TSX ソースとは異なります。出典、変更と第三者ライセンスは [NOTICE](NOTICE.md)、C++ 版の依存関係は [ビルドガイド](native/reference.md#ビルドと検証) を確認してください。

[困ったとき](https://github.com/yomihime/voice-changer/blob/master/docs/faq.md) · [配布物の選び方](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.md)
