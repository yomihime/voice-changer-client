// Included by gui.cpp. These actions all run on the window thread, including
// WM_HOTKEY when the window is minimized.
void toggleRecording() {
    auto& c=client;
    if (c.recorder.active()) {
        c.recorder.stop();
        return;
    }
    if (!c.read().adjustable() || c.cancel.load()) return;
    try {
        c.recorder.start(vc::appDirectory()/"recordings");
        // Stop may have arrived during file creation.
        if (!c.read().streaming || c.cancel.load()) c.recorder.stop();
        if (c.exportStatus!=1) c.exportStatus=0;
    } catch (...) {
        c.update([](View& v){v.error=tr("无法写入文件，请检查剩余空间和目录权限");});
    }
}

void dispatch(vc::HotAction action) {
    using A=vc::HotAction;
    auto& c=client;
    const auto v=c.read();
    if (action==A::ToggleLive) {
        if (v.streaming) c.cancel.store(true);
        else if (c.live && !c.studio && !overlay.active() && !v.running && routeHint(v,c.options).empty())
            c.run(Job::Live);
        return;
    }
    if (!v.streaming) return;
    if (action==A::Record) return toggleRecording();
    if (action==A::Reset) return c.resetBuffer();
    if (!v.adjustable()) return;
    const auto& h=v.connection;
    vc::LiveCommand cmd;
    if (action==A::Bypass) {
        cmd.passthrough=!v.progress.passthrough;
    } else {
        // Never apply unrelated, unfinished edits from the studio via a hotkey.
        if (!h.catalog || v.switching() || v.differs(h.tuning) || !v.model()) return;
        if (action==A::PitchUp || action==A::PitchDown) {
            if (!h.tuningAvailable || !v.model()->supportsParameter("pitch",h.backend)) return;
            auto t=h.tuning;
            t.tran+=action==A::PitchUp?1:-1;
            if(t.tran < -24 || t.tran>24) return;
            cmd.tuning=t;
        } else if (action==A::Previous || action==A::Next) {
            if (h.shared && !h.sharedSwitch) return;
            const auto& models=h.catalog->models;
            const auto size=models.size();
            auto index=static_cast<std::size_t>(v.model()-models.data());
            for(std::size_t step=1;step<size;++step) {
                index=(index+(action==A::Next?1:size-1))%size;
                const auto& m=models[index];
                if (!m.descriptor.playbackOnly && m.supportsBackend(h.backendFor(m))) {
                    cmd.slot=m.slot;
                    break;
                }
            }
            if (cmd.slot<0) return;
        } else return;
    }
    c.submit(std::move(cmd));
}

void exportRecording() {
    auto& c=client;
    auto source=c.recorder.lastFile();
    if (source.empty() || c.exportStatus==1) return;
    wchar_t path[32768]{};
    wcscpy_s(path,source.filename().c_str());
    OPENFILENAMEW d{};
    d.lStructSize=sizeof d;
    d.hwndOwner=GetActiveWindow();
    d.lpstrFilter=L"WAV (*.wav)\\0*.wav\\0\\0";
    d.lpstrFile=path;
    d.nMaxFile=32768;
    d.lpstrDefExt=L"wav";
    const auto title=fs::u8path(tr("选择新文件名（保留现有文件）")).wstring();
    d.lpstrTitle=title.c_str();
    d.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&d)) return;
    if(c.exportThread.joinable()) c.exportThread.join();
    c.exportStatus=1;
    try {
        c.exportThread=std::thread([source,dest=fs::path(path)]{
            client.exportStatus=vc::Recorder::exportFile(source,dest)?2:-1;
            requestUpdate();
        });
    } catch (...) { c.exportStatus=-1; }
}

void recordingsFolder() {
    try {
        auto dir=vc::appDirectory()/"recordings";
        fs::create_directories(dir);
        if(reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",dir.c_str(),nullptr,nullptr,SW_SHOWNORMAL))>32) return;
    } catch (...) {}
    client.update([](View& v){v.error=tr("无法打开录音目录");});
}

void liveBar(Layout& l,float w,const View& v) {
    auto& c=client;
    const bool dry=v.streaming && v.progress.passthrough;
    const bool recording=c.recorder.active();
    const auto last=c.recorder.lastFile();
    const auto failure=c.recorder.error();
    const int copying=c.exportStatus.load();
    const auto keys=c.hotkeys?c.hotkeys->error(c.desktop.language):std::string{};
    const float keyWidth=134,recordWidth=144,passWidth=156;
    l.button("pass",0,0,passWidth,40,dry?tr("恢复变声"):tr("主输出原声直通"),
             []{dispatch(vc::HotAction::Bypass);},v.adjustable(),dry?Style::Danger:Style::Outline);
    l.button("record",passWidth+10,0,recordWidth,40,
             recording?tr("停止录音 ")+timeText(c.recorder.frames()):tr("录制主输出"),
             toggleRecording,recording||v.adjustable(),recording?Style::Danger:v.adjustable()?Style::Soft:Style::Outline);
    l.button("export.wav",passWidth+recordWidth+20,0,118,40,copying==1?tr("导出中…"):tr("导出 WAV"),
             exportRecording,!recording&&!last.empty()&&copying!=1);
    l.button("recordings",passWidth+recordWidth+148,0,112,40,tr("录音目录"),recordingsFolder);
    l.button("keys",w-keyWidth,0,keyWidth,40,tr("全局快捷键"),[]{
        if(client.hotkeys) overlay.begin(Panel::Keys);
    },bool(c.hotkeys),Style::Soft);
    std::string info;
    const bool warning=dry || !failure.empty() || copying<0 || !keys.empty();
    if (dry) info=tr("直通中，主输出正在发送原声")+(recording?"   ·   "+tr("正在录制主输出"):std::string{});
    else if (!failure.empty()) {
        if (failure=="recording_overflow" || failure=="recording_limit") info=tr("录音达到上限或写入过慢，已停止");
        else if(failure=="recording_empty") info=tr("未录到音频");
        else info=tr("录音保存失败，请检查录音目录和磁盘空间");
    }
    else if (copying<0) info=tr("导出失败，请选择不存在的新 WAV 文件");
    else if (!keys.empty()) info=keys;
    else if (recording) info=tr("正在录制主输出，开启直通也会录入原声");
    else if (copying==2) info=tr("文件已保存");
    else if (!last.empty()) info=tr("上次录音 ")+last.filename().u8string();
    else info=tr("直通会将原声送到主输出，录音也会包含原声");
    l.text("rec.info",1,42,w-2,27,info,14,warning?palette.red:palette.muted,warning?600:450);
}
