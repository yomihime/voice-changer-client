import { jsxRuntimeExports as jsx, reactExports as React, useTheme } from "../../vendor/recovered-runtime.js";
import { useAppRoot } from "../../state/app-root-context.js";
import { useAppState } from "../../state/app-state-context.js";

const labels = { input: "入力", output: "主出力", monitor: "モニター" };
const sources = { file: "ファイル", sample: "サンプル", capture: "画面共有" };

function channelState(key, selected, gain, running, metrics) {
  if (!selected || selected === "none") return "未選択";
  if (!running) return gain === 0 ? "音量 0" : "停止中";
  const route = metrics?.[key];
  if (key !== "input") {
    if (route?.deviceId !== selected) return "接続中";
    if (route.error) return "接続失敗";
    if (!route.active) return "接続中";
    const diagnostics = route.diagnostics;
    const player = diagnostics?.element;
    if (player?.errorCode || diagnostics?.sourceMatchesConfiguredStream === false || player?.streamActive === false) return "再生エラー";
    if (player?.paused) return "一時停止";
    if (player?.muted || player?.volume === 0) return "ミュート";
  } else if (!metrics?.inputActive) return "準備中";
  if ((metrics?.actualGains?.[key] ?? gain) === 0) return "音量 0";
  const tracks = metrics?.[key + "Stream"]?.tracks;
  if (tracks?.some(track => track.readyState === "ended")) return "切断";
  if (tracks?.some(track => track.muted || track.enabled === false)) return "ミュート";
  return key === "input" ? "入力中" : "接続済み";
}

export function AudioLevels() {
  const { isStarted, isClientInitialized, getAudioMetrics, inputAudioType, selectedInputAudioDeviceId,
    outputAudio, monitorAudio, nodeInputGain, nodeOutputGain, nodeMonitorGain } = useAppState();
  const { audioInputs, audioOutputs } = useAppRoot();
  const { palette } = useTheme();
  const running = isStarted && isClientInitialized;
  const [sample, setSample] = React.useState(null);
  React.useEffect(() => {
    if (!running) { setSample(null); return; }
    const update = () => setSample(getAudioMetrics());
    update();
    const timer = setInterval(update, 150);
    return () => clearInterval(timer);
  }, [running, getAudioMetrics]);
  const metrics = running ? sample : null;
  const input = inputAudioType === "microphone" ? selectedInputAudioDeviceId : inputAudioType;
  const channels = [["input", input, nodeInputGain], ["output", outputAudio, nodeOutputGain], ["monitor", monitorAudio, nodeMonitorGain]];
  const errors = [];
  const rows = channels.map(([key, selected, gain]) => {
    const status = channelState(key, selected, gain, running, metrics);
    const route = metrics?.[key];
    if (route?.error && route.deviceId === selected) errors.push(route.error);
    const rms = metrics?.[key + "Rms"];
    const measured = Number.isFinite(rms) && status !== "未選択";
    const db = measured && rms > 0 ? 20 * Math.log10(rms) : -Infinity;
    const value = !measured ? "—" : db < -90 ? "< −90" : db.toFixed(1);
    const device = (key === "input" ? audioInputs : audioOutputs).find(item => item.deviceId === selected);
    const description = device?.label || sources[selected] || "音声設定で確認";
    const color = db >= 0 ? palette.warning.main : palette.primary.main;
    return jsx.jsxs("div", {
      "data-audio-level": key, "data-audio-state": status,
      style: { display: "grid", gap: "8px", alignItems: "center", gridTemplateColumns: "5em minmax(0, 1fr) 4em 5em" },
      children: [
        jsx.jsx("span", { children: labels[key] }),
        jsx.jsxs("div", { style: { minWidth: 0 }, children: [
          jsx.jsx("div", { title: description, style: { textOverflow: "ellipsis", whiteSpace: "nowrap", overflow: "hidden" }, children: description }),
          jsx.jsx("div", { "aria-hidden": true, style: { height: "5px", borderRadius: "4px", background: palette.action.disabledBackground, overflow: "hidden" },
            children: jsx.jsx("div", { style: { height: "100%", background: color, width: Math.min(100, Math.max(0, (db + 90) / 0.9)) + "%" } }) })
        ] }),
        jsx.jsx("span", { style: { textAlign: "right", fontVariantNumeric: "tabular-nums" }, children: value }),
        jsx.jsx("span", { style: { textAlign: "right" }, children: status })
      ]
    }, key);
  });
  return jsx.jsxs("section", { "aria-label": "音声レベル", style: {
    display: "grid", gap: "6px", fontSize: "12px", marginBottom: "16px", marginTop: "8px",
    backgroundColor: palette.background.paper, color: palette.text.primary,
    border: "1px solid " + palette.divider, borderRadius: "8px", padding: "8px 12px"
  }, children: [
    jsx.jsx("div", { style: { color: palette.text.secondary }, children: "アプリ内の音量調整後 · RMS（dBFS）" }),
    rows,
    errors.length > 0 && jsx.jsx("div", { role: "alert", style: { color: palette.error.main, overflowWrap: "anywhere" }, children: errors.join(" ") }),
    (nodeInputGain === 0 || (outputAudio !== "none" && nodeOutputGain === 0)) &&
      jsx.jsx("div", { role: "status", children: "音量が 0 の経路があります。音量設定で調整してください。" })
  ] });
}
