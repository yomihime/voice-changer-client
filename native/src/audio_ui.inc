#include "afx_ui.inc"

std::string gateLabel(float threshold) {
    if (threshold<=0) return tr("关闭");
    char value[64];
    std::snprintf(value,sizeof(value),threshold<.001f?"%.4f  /  %.0f dB":"%.3f  /  %.0f dB",threshold,20*std::log10(threshold));
    return value;
}
void selectGate() {
    auto& dsp=client.options.processing;
    std::vector<std::string> labels;
    static constexpr float steps[]={0,.0001f,.0005f,.001f,.002f,.003f,.005f,.008f,.01f,.015f,.02f,.025f,
        .03f,.04f,.05f,.06f,.07f,.08f,.09f,.1f,.12f,.15f,.2f,.25f,.3f,.4f,.5f};
    int current=-1;
    for(float s:steps) {
        if(std::abs(dsp.gate-s)<.000001f) current=int(labels.size());
        labels.push_back(gateLabel(s));
    }
    menuChoice(std::move(labels),current,[](int row){client.options.processing.gate=steps[row];});
}
void chooseFrequency(bool high) {
    auto& dsp=client.options.processing;
    int& value=high?dsp.highPassHz:dsp.lowPassHz;
    std::vector<int> hz=high?std::vector<int>{0,20,40,60,70,80,90,100,110,120,140,160,180,200,250,300,400,500,800,1000,1500,2000}:
        std::vector<int>{0,1000,1500,2000,3000,4000,5000,6000,7000,8000,9000,10000,11000,12000,14000,16000,18000,20000};
    std::vector<std::string> labels;
    std::vector<int> available;
    int selected=-1;
    for(int n:hz) {
        if(n && (high?(dsp.lowPassHz&&n>=dsp.lowPassHz):dsp.highPassHz>=n)) continue;
        if(n==value) selected=int(labels.size());
        labels.push_back(n?std::to_string(n)+" Hz":tr("关闭"));
        available.push_back(n);
    }
    menuChoice(std::move(labels),selected,[&value,available](int row){value=available.at(row);});
}
std::string durationLabel(int frames) {
    if(frames<0) return "—";
    if(frames<48000) return std::to_string(int(std::round(frames/48.)))+" ms";
    char value[32];
    std::snprintf(value,sizeof(value),"%.2f s",frames/48000.);
    return value;
}
std::vector<int> contextChoices(const View& v,bool extra) {
    std::vector<int> ms=extra?std::vector<int>{0,80,160,340,680,1360,2730,3000,4000,5000,6000,7000,8000,9000,10000}
                              :std::vector<int>{5,10,15,20,25,30,40,50,60,70,80,90,100,120,150,200};
    if(v.connection.hybridContext) {
        if(extra && v.connection.hybridWideWindows) ms.assign(vc::hybridWideExtraMs.begin(),vc::hybridWideExtraMs.end());
        else if(extra) ms.assign(vc::hybridExtraMs.begin(),vc::hybridExtraMs.end());
        else ms.assign(vc::hybridFadeMs.begin(),vc::hybridFadeMs.end());
        if(!extra&&!v.connection.hybridWideWindows) ms.erase(std::remove(ms.begin(),ms.end(),80),ms.end());
        if(!v.connection.hybridLongContext) {
            ms.erase(std::upper_bound(ms.begin(),ms.end(),extra?640:60),ms.end());
        }
    }
    if(!extra && v.connection.backend=="official") ms.insert(ms.begin(),0);
    if(!extra&&!v.connection.hybridMultiBlockFade) ms.erase(std::remove_if(ms.begin(),ms.end(),[&](int t){
        return t*48>v.draft.chunk*128;
    }),ms.end());
    return ms;
}
void contextLength(bool extra) {
    const auto v=client.read();
    const auto ms=contextChoices(v,extra);
    int current=extra?v.draft.extraFrames:v.connection.hybridMultiBlockFade?v.draft.crossfadeFrames:
        std::min(v.draft.crossfadeFrames,v.draft.chunk*128);
    std::vector<std::string> labels;
    int selected=-1;
    for(int t:ms) {
        if(current==t*48) selected=int(labels.size());
        labels.push_back(durationLabel(t*48)+"    ·    "+std::to_string(t*48));
    }
    menuChoice(std::move(labels),selected,[extra,ms](int row){
        edit([&](auto& draft){(extra?draft.extraFrames:draft.crossfadeFrames)=ms.at(row)*48;});
    });
}

void processingPanel(Layout& l,float w,const View& v) {
    const auto& h=v.connection;
    const auto& t=v.draft;
    const float side=(w-18)/2, x=side+18, field=146, value=side-field-20;
    const bool free=!v.running;
    const bool ready=(free||v.adjustable())&&v.model()&&!v.switching()&&h.ready&&h.tuningAvailable&&!h.busy&&!h.passthrough;
    auto& dsp=client.options.processing;
    l.box("input.fx",0,0,side,420,palette.paper,17,true);
    l.text("input.fx.title",20,13,side-151,38,tr("音频处理"),20,palette.ink,650);
    l.button("input.fx.clear",side-126,15,106,34,tr("全部关闭"),[]{client.options.processing={};client.options.effects={};client.options.afx.enabled=false;},free,Style::Soft);
    auto row=[&](const std::string& id,float xx,float y,const std::string& label,const std::string& text,Action fn,bool enabled,Style style=Style::Outline){
        l.text(id+".title",xx+20,y,124,40,label,16,palette.ink,500);
        l.button(id,xx+field,y,value,40,text,fn,enabled,style,label+" "+text);
    };
    row("gate",0,66,tr("噪声门"),gateLabel(dsp.gate),selectGate,free);
    l.text("minus.gate",20,115,side-154,32,tr("低于阈值时逐渐静音"),14,palette.muted);
    for(int delta:{-1,1}) {
        l.button(delta<0?"gate.minus":"gate.plus",side-(delta<0?127:70),114,50,34,delta<0?"−":"+",
            [delta]{auto& gate=client.options.processing.gate;gate=std::clamp(int(std::lround(gate*1000))+delta,0,500)/1000.f;},
            free&&(delta<0?dsp.gate>0:dsp.gate<.5f),Style::Outline,delta<0?tr("降低门限"):tr("提高门限"));
    }
    l.box("input.rule",20,164,side-40,1,palette.line);
    const auto& fx=client.options.afx;
    const bool replaces=fx.enabled && fx.route!=vc::AfxSettings::Route::Output;
    const float afxWidth=std::min(110.f,value*.55f);
    l.text("denoise.title",20,182,124,40,tr("噪声抑制"),16,palette.ink,500);
    l.button("denoise",field,182,value-8-afxWidth,40,replaces?"—":dsp.denoise?tr("开启"):tr("关闭"),
        []{auto& on=client.options.processing.denoise;on=!on;},free&&!replaces,dsp.denoise?Style::Soft:Style::Outline);
    l.button("afx.open",side-20-afxWidth,182,afxWidth,40,fx.enabled?(fx.mode==vc::AfxSettings::Mode::Soft?tr("轻声保护"):"AFX "+std::to_string(fx.mixPercent(fx.strength))+"%"):afxWidth<108?"AFX":"NVIDIA AFX",
        []{client.afxPanel=true;},true,fx.enabled?Style::Primary:Style::Soft);
    row("hpf",0,238,tr("高通滤波"),dsp.highPassHz?std::to_string(dsp.highPassHz)+" Hz":tr("关闭"),[]{chooseFrequency(true);},free);
    row("lpf",0,294,tr("低通滤波"),dsp.lowPassHz?std::to_string(dsp.lowPassHz)+" Hz":tr("关闭"),[]{chooseFrequency(false);},free);
    const auto& wet=client.options.effects;
    row("fx.output",0,350,tr("输出效果"),wet.limiter||wet.compressor||wet.deEsser?tr("开启"):tr("关闭"),
        []{overlay.begin(Panel::Effects);},true,Style::Soft);
    l.box("context",x,0,side,420,palette.paper,17,true);
    l.text("context.title",x+20,13,side-152,38,tr("推理与衔接"),20,palette.ink,650);
    l.button("context.undo",w-126,15,106,34,tr("撤销修改"),[]{
        auto view=client.read();
        edit([&](auto& d){d=view.preset.value_or(view.connection.tuning);});
    },ready&&v.differs(v.preset.value_or(h.tuning)),Style::Soft);
    row("context.block",x,66,tr("音频分块"),blockLabel(t.chunk),[]{selectSetting(3);},ready&&(!client.options.shared||v.canChangeWindow()));
    if(v.model()&&v.model()->beatrice()) {
        l.text("context.beatrice",x+20,131,side-40,35,
            v.targetBackend()=="hybrid"?"Beatrice  ·  FP32  ·  "+beatriceDevice(h.inference,h.inference.profile):v.targetBackend()=="beatrice-open"?beatriceLabel(v.targetBackend())+" / CPU":tr("Beatrice V2 在 CPU 上进行流式推理。"),15,palette.ink,550);
        l.text("context.hint",x+20,171,side-40,30,tr("声音断续时，请尝试更长的分块"),14,palette.muted);
        return;
    }
    const bool hybrid=h.backend=="hybrid";
    row("context.extra",x,hybrid?116:125,tr("额外推理"),durationLabel(t.extraFrames),[]{contextLength(true);},ready&&(!hybrid||(h.hybridContext&&(!client.options.shared||v.canChangeWindow())))&&t.extraFrames>=0);
    const int overlap=h.hybridMultiBlockFade?t.crossfadeFrames:std::min(t.crossfadeFrames,t.chunk*128);
    row("context.fade",x,hybrid?166:184,tr("交叉淡化"),durationLabel(overlap),[]{contextLength(false);},ready&&(!hybrid||h.hybridContext)&&t.crossfadeFrames>=0);
    if(hybrid) {
        const auto supports=[&](const char* key){
            return v.model()&&!v.switching()&&v.model()->supportsParameter(key,h.backend);
        };
        if(supports("rmvpe_threshold")) {
            char text[40];
            std::snprintf(text,sizeof(text),"RMVPE   %.4g",t.rmvpeThreshold);
            row("context.threshold",x,216,tr("有声阈值"),text,[value=t.rmvpeThreshold]{
                const std::vector<double> levels={0.,.01,.02,.03,.04,.05,.075,.1,.15,.2,.25,.3,.4,.5,.6,.7,.8,.9,1.};
                std::vector<std::string> labels;
                int selected=-1;
                for(double level:levels) {
                    if(std::abs(value-level)<1e-6) selected=int(labels.size());
                    char label[32];
                    std::snprintf(label,sizeof(label),"%.3g",level);
                    labels.push_back(level==.03?std::string(label)+"  ·  "+tr("默认"):label);
                }
                menuChoice(std::move(labels),selected,[levels](int i){
                    edit([&](auto& d){d.rmvpeThreshold=levels.at(i);});
                });
            },ready);
        } else {
            row("context.detector",x,216,tr("音高提取"),v.model()&&!v.model()->f0?"—":t.f0Detector,[]{},false);
        }
        const int mode=t.volumeMode=="sqrt"?1:t.volumeMode=="off"?2:0;
        const std::vector<std::string> modes={tr("RMS 包络混合"),tr("分块平方根"),tr("关闭")};
        row("context.volume",x,266,tr("音量处理"),modes[mode],[modes,mode]{
            menuChoice(modes,mode,[](int i){
                edit([i](auto& d){d.volumeMode=i==1?"sqrt":i==2?"off":"rms";});
            });
        },ready&&supports("volume_mode"));
        const bool available=mode==0&&supports("rms_mix");
        const int n=int(std::round(t.rmsMixRate*100));
        l.text("mix.title",x+20,316,124,40,tr("RMS 混合"),16,palette.ink,500);
        l.text("mix.value",w-136,316,76,40,available?std::to_string(n)+"%":"—",17,palette.ink,550,1);
        for(int delta:{-1,1}) {
            l.button(delta<0?"mix.minus":"mix.plus",w-(delta<0?176:60),316,40,40,delta<0?"−":"+",
                [n,delta]{edit([=](auto& d){d.rmsMixRate=std::clamp(n+5*delta,0,100)/100.;});},
                ready&&available&&(client.options.shared||!client.options.target.remote())&&(delta<0?n>0:n<100),Style::Outline,
                (delta<0?tr("降低"):tr("提高"))+tr("RMS 混合"));
        }
        if(supports("index_scope")) {
            indexScopeRow(l,x+20,366,side-40,t,ready);
            return;
        }
        l.text("context.device",x+20,368,side-40,32,!h.hybridContext?tr("更新 Hybrid 至 1.7 后可调整衔接"):
               h.device=="CPU"&&t.extraFrames>=48000?tr("CPU 负载过高时，请缩短额外推理"):
               client.options.shared&&!v.canChangeWindow()?tr("共享模式沿用服务端的额外推理长度"):
                   tr("历史越长，推理负载通常越高。"),14,palette.muted,550);
        return;
    }
    l.box("context.info",x+20,250,side-40,103,palette.subtle,12);
    l.text("context.info1",x+34,257,side-68,28,tr("额外推理会参考过去的声音。"),14,palette.ink,550);
    l.text("context.info2",x+34,286,side-68,26,tr("历史越长，推理负载通常越高。"),14,palette.muted);
    l.text("context.info3",x+34,314,side-68,26,tr("RTF 持续超过 1 时请缩短历史。"),14,palette.muted);
    l.text("context.device",x+20,368,side-40,32,overlap<t.crossfadeFrames?tr("实际淡化长度受分块限制"):
           h.ready?h.modelName+"   /   "+h.device:tr("等待加载模型"),15,palette.muted,550);
}
