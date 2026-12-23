# Voice Changer Client · ライセンスと出典

[MIT License](LICENSE) · [日本語](README.md) · [简体中文](README.zh-CN.md) · [English](README.en.md)

## Windows Client

Windows 用のネイティブクライアントは [如月怜 (yomihime)](https://github.com/yomihime) が開発・保守しています。Windows 版は C++ と EUI-NEO を使用します。「製品情報」のライセンス画面と、配布 ZIP の `licenses/VoiceChangerNative/` で、プロジェクトと同梱ライブラリのライセンスを確認できます。

The native Windows client is developed and maintained by 如月怜 (yomihime) and contributors. Upstream VCClient code retains its original authors and licenses.

The Windows ZIP includes the project license and `THIRD-PARTY-NOTICES.txt`.
The latter covers EUI-NEO, GLFW, miniaudio, nlohmann/json and supporting
libraries. The optional NVIDIA Audio Effects installer and its models are
obtained separately from NVIDIA. Voice models have their own terms.

Portions of this software are copyright © 1996–2024 The FreeType Project
(www.freetype.org). All rights reserved.

- [FreeType 2.13.3 license](native/licenses/FTL.txt)
- [glad 0.1.34 license](native/licenses/glad.txt)

Windows 版的 MIT 许可和第三方声明随 ZIP 提供，也可以在客户端「关于与许可证」中查看。单独安装的运行时、模型和素材各自适用其提供方的条款。

## Web UI の出典 / Web UI provenance

原生 C++ 客户端由如月怜（yomihime）及贡献者开发。下面的恢复说明仅适用于 Web 界面。

Web 界面基于 w-okada/voice-changer 的 `vcclient_win_cuda_2.1.4-alpha.zip`，
实际页面入口为 `dist/main/web_front/index.html`。
发布包 SHA-256：`58ced135e0768a9f382461fab13a8967520fde2d307d39c0ab4b830040f9c70f`。

`reference/v2.1.4-alpha/app.js` 保留拆分前从发布版 `assets/index-D8G8J-aW.js`
格式化、适配得到的 JavaScript；这不是原作者的 TypeScript/TSX 源码。
参考 CSS 来自 `index-GtP8_cVt.css`，ponyfill 和 public 资源来自同一发布包。
参考文件以 SHA-256 校验，不参与构建。

恢复和修改后的 Web UI 保留在 `src/`、`recovered/` 和 `src-tauri/`。相关清单用于说明该版本的来源。

保留上游版权注释、根目录 LICENSE、`public/licenses-js.json`、
`public/licenses-py.json` 及 `public/assets/licenses/`；这些清单是发布包的来源记录，
不表示本仓库重新分发了其中全部组件。原发布包的 JVNV 样例音频（CC BY-SA 4.0）
不随本仓库分发，署名与说明保留于 `public/assets/voices/JVNV/`。
