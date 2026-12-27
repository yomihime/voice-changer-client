// All coordinates use the same scale, palette and text metrics as Layout.
// Menus are composed last, so they stay over an open settings panel.
constexpr auto tickPath="M5 12l4 4 10-10";
constexpr auto downPath="M6 9l6 6 6-6";
constexpr auto closePath="M6 6l12 12M6 18L18 6";
constexpr auto trayPath="M4 14v5h16v-5M12 3v11M7 9l5 5 5-5";
constexpr auto exitPath="M12 3v9M6 6a9 9 0 1 0 12 0";

void iconButton(Layout& l,std::string id,float x,float y,const char* svg,std::string name,Action action,bool enabled=true) {
    l.button(id,x,y,32,32,"",std::move(action),enabled,Style::Plain,name);
    l.icon(id+".icon",x+7,y+7,18,svg,enabled?palette.ink:palette.muted);
}

void closePanel(Layout& l,float width) {
    const bool exit=overlay.close==vc::CloseAction::Exit;
    for(int i=0;i<2;++i) {
        const auto id=i?"close.exit":"close.tray";
        const float y=76+i*86.f,w=width-52;
        const bool selected=(i==int(exit));
        const auto title=tr(i?"退出客户端":"最小化到系统托盘");
        const auto tip=tr(i?"停止变声并保存录音，服务端继续运行。":"变声、录音和快捷键将继续运行。");
        const auto color=i?palette.red:palette.accent;
        const auto bg=i?palette.dangerTile:palette.tint;
        l.ui.rect(id).position(l.left+26*l.s,l.top+y*l.s).size(w*l.s,76*l.s).radius(12*l.s)
            .border((selected?1.7f:1.f)*l.s,selected?color:palette.line)
            .states(selected?bg:palette.paper,bg,bg)
            .accessible(eui::AccessibleRole::Radio,title+"  "+tip).accessibleChecked(selected)
            .focusGroup("close.action").activateOnFocus(true)
            .onClick([i]{overlay.close=i?vc::CloseAction::Exit:vc::CloseAction::Tray;requestUpdate();}).build();
        l.icon(std::string(id)+".icon",42,y+24,26,i?exitPath:trayPath,selected?color:palette.muted);
        l.text(std::string(id)+".label",81,y+8,w-93,30,title,17,selected?color:palette.ink,650);
        l.ui.text(std::string(id)+".desc").position(l.left+81*l.s,l.top+(y+36)*l.s).size((w-95)*l.s,35*l.s)
            .text(tip).fontSize(14.6f*l.s).color(palette.muted).maxLines(2).build();
        l.box(std::string(id)+".radio",width-65,y+28,20,20,selected?color:palette.paper,10,!selected);
        if(selected) l.icon(std::string(id)+".tick",width-63,y+30,16,tickPath,palette.onSolid);
    }
    const auto check=tr("记住我的选择（可在托盘菜单修改）");
    l.ui.rect("remember").position(l.left+24*l.s,l.top+249*l.s).size((width-48)*l.s,40*l.s)
        .states(palette.paper,palette.subtle,palette.tint).radius(8*l.s).accessible(eui::AccessibleRole::CheckBox,check)
        .accessibleChecked(overlay.remember).onClick([]{overlay.remember=!overlay.remember;requestUpdate();}).build();
    l.box("remember.box",30,260,18,18,overlay.remember?palette.accent:palette.paper,5,!overlay.remember);
    if(overlay.remember) l.icon("remember.tick",31,261,16,tickPath,palette.onSolid);
    l.text("remember.label",58,249,width-86,40,check,14,palette.muted,500);
    l.box("confirm.line",26,298,width-52,1,palette.line);
    l.button("close.cancel",width-276,316,92,42,tr("取消"),[]{overlay.dismiss();});
    l.button("close.ok",width-172,316,146,42,exit?tr("退出客户端"):tr("收起到托盘"),[]{
        const auto choice=overlay.close;
        const bool remember=overlay.remember;
        overlay.dismiss();
        if(client.tray) client.tray->confirm(choice,remember);
    },true,exit?Style::Danger:Style::Primary);
}

void commitDetails() {
    auto length=[](const std::string& s){
        return std::count_if(s.begin(),s.end(),[](unsigned char c){return (c&0xc0)!=0x80;});
    };
    if(overlay.name.find_first_not_of(" \t\r\n")==std::string::npos) overlay.error=tr("请填写模型名称");
    else if(length(overlay.name)>128 || length(overlay.description)>2048)
        overlay.error=tr("名称最多 128 字，描述最多 2048 字");
    else {
        changeForm([](auto& f){f.name=overlay.name; f.description=overlay.description;});
        overlay.dismiss();
    }
    requestUpdate();
}

void detailsPanel(Layout& l,float width) {
    components::InputStyle field;
    field.background=palette.subtle; field.focused=palette.paper; field.text=palette.ink; field.placeholder=palette.muted;
    field.border=palette.line; field.focusBorder=field.cursor=palette.accent; field.radius=9*l.s; field.shadow={};
    for(int i=0;i<2;++i) {
        const auto id=i?"details.desc":"details.name";
        const auto label=tr(i?"描述":"名称");
        const float y=i?161.f:68.f;
        l.text(std::string(id)+".caption",26,y,width-52,29,label,15,palette.ink,550);
        components::input(l.ui,id).position(l.left+26*l.s,l.top+(y+32)*l.s)
            .size((width-52)*l.s,(i?133:44)*l.s).style(field).fontSize(17*l.s).inset(12*l.s)
            .value(i?overlay.description:overlay.name).accessibleName(label)
            .placeholder(tr(i?"添加描述":"填写名称")).multiline(i!=0).scrollbar(i!=0)
            .onChange([i](const std::string& text){
                (i?overlay.description:overlay.name)=text;
                overlay.error.clear();
            }).build();
    }
    l.text("details.warning",26,329,width-52,30,overlay.error,14,palette.red);
    l.button("details.cancel",width-252,365,102,42,tr("取消"),[]{overlay.dismiss();});
    l.button("details.confirm",width-138,365,112,42,tr("确定"),commitDetails,true,Style::Primary);
}

void shortcutsPanel(Layout& l,float width) {
    static const auto mods=vc::Hotkeys::choices(true);
    static const auto keys=vc::Hotkeys::choices(false);
    const auto lang=language.load();
    const bool writable=client.hotkeys && client.hotkeys->writable();
    for(int i=0;i<int(overlay.keys.size());++i) {
        const auto id="binding."+std::to_string(i);
        const float y=70+i*47.f;
        const auto action=vc::Hotkeys::actionName(i,lang);
        auto chord=overlay.keys[i];
        l.text(id+".name",26,y,width-391,38,action,15,palette.ink,550);
        for(int part=0;part<2;++part) {
            const auto key=id+(part?".main":".mod");
            const auto& choices=part?keys:mods;
            UINT value=part?HIWORD(chord):LOWORD(chord);
            if(!part && !value) value=mods.front().value;
            int selected=0;
            std::vector<std::string> labels;
            if(part) labels.push_back(tr("未绑定"));
            for(auto& item:choices) {
                if(item.value==value) selected=int(labels.size());
                labels.push_back(item.text);
            }
            const float x=width-(part?193.f:370.f), w=part?119.f:167.f;
            const auto label=labels.at(selected);
            l.button(key,x,y,w,38,"",[part,i,selected,labels]{
                menuChoice(labels,selected,[part,i](int j){
                    auto& chord=overlay.keys.at(i);
                    auto mod=LOWORD(chord)?LOWORD(chord):mods.front().value;
                    if(part) chord=j?MAKELONG(mod,keys.at(j-1).value):0;
                    else chord=MAKELONG(mods.at(j).value,HIWORD(chord));
                    overlay.error.clear();
                });
            },writable,Style::Outline,action+"  "+label);
            l.text(key+".value",x+12,y,w-38,38,label,14,value?palette.ink:palette.muted,500);
            l.icon(key+".arrow",x+w-25,y+11,16,downPath,palette.muted);
        }
        iconButton(l,id+".clear",width-58,y+3,closePath,tr("清除绑定")+"  "+action,[i]{
            overlay.keys[i]=0; overlay.error.clear();
        },chord && writable);
    }
    l.text("keys.tip",26,445,width-52,32,overlay.error.empty()?tr("切换到其他应用时，快捷键仍然生效"):overlay.error,
           14,overlay.error.empty()?palette.muted:palette.red);
    l.button("keys.cancel",width-252,486,102,42,tr("取消"),[]{overlay.dismiss();});
    l.button("keys.save",width-138,486,112,42,tr("保存"),[]{
        auto bindings=overlay.keys;
        for(auto& chord:bindings) if(!HIWORD(chord)) chord=0;
        overlay.error=client.hotkeys->apply(bindings,language.load());
        if(overlay.error.empty()) overlay.dismiss();
    },writable,Style::Primary);
}

#include "about_ui.inc"

std::string embedderName(const std::string& key) {
    if(key=="hubert_base_l9fp") return "HuBERT · L9 + FP";
    if(key=="hubert_base_l12") return "HuBERT · L12";
    if(key=="hubert_base_japanese_l9fp") return "HuBERT JP · L9 + FP";
    if(key=="hubert_base_japanese_l12") return "HuBERT JP · L12";
    if(key=="contentvec") return "ContentVec 500";
    if(key=="whisper") return "Whisper Tiny";
    if(key=="applio_chinese_hubert_base_l12") return "Applio ZH · L12";
    if(key=="applio_korean_hubert_base_l12") return "Applio KO · L12";
    if(key=="applio_japanese_hubert_base_l12") return "Applio JA · L12";
    return key;
}

void embedderPanel(Layout& l,float w) {
    const auto view=client.read();
    const auto* model=view.model();
    if(!model) return;
    const auto& m=*model;
    const auto base=m.embedder+"   ·   L"+std::to_string(m.layer)+(m.projection?" + FP":"");
    l.box("emb.card",24,66,w-48,84,navy,12);
    l.text("emb.slot",42,74,w-84,34,"#"+std::to_string(m.slot)+"   "+m.name,18,mint,650);
    l.text("emb.desc",42,108,w-84,30,"RVC   /   "+std::to_string(m.channels)+" D   ·   "+tr("默认")+"   "+base,14,white);
    std::vector<std::string> keys{""},names{tr("默认")+"   ·   "+base};
    for(const auto& k:m.embedders) {keys.push_back(k);names.push_back(embedderName(k));}
    auto it=std::find(keys.begin(),keys.end(),overlay.embedder);
    const int index=it==keys.end()?-1:int(it-keys.begin());
    const auto value=index<0?tr("覆盖不可用，使用默认"):names[index];
    l.button("emb.choose",24,166,w-48,44,"",[keys,names,index]{
        menuChoice(names,std::max(index,0),[keys](int choice){overlay.embedder=keys.at(choice);});
    },true,Style::Outline,value);
    l.text("emb.value",40,166,w-112,44,value,16,palette.ink,550);
    l.icon("emb.arrow",w-55,179,18,downPath,palette.muted);
    l.text("emb.availability",26,216,w-52,30,tr("仅列出已安装且维度匹配的嵌入器。"),14,palette.muted);
    l.ui.text("emb.warning").position(l.left+26*l.s,l.top+257*l.s).size((w-52)*l.s,75*l.s)
        .text(tr("更换会影响发音和索引匹配。确认后将测试推理，成功才保存到当前模型槽。"))
        .fontSize(16*l.s).color(palette.ink).maxLines(3).build();
    l.button("emb.cancel",w-300,337,110,42,tr("取消"),[]{overlay.dismiss();});
    l.button("emb.apply",w-176,337,152,42,tr("验证并保存"),[]{
        overlay.dismiss();
        client.run(Job::Embedder,overlay.embedder);
    },index>=0 && (overlay.embedder!=m.overrideEmbedder || m.activeOverride!=m.overrideEmbedder),Style::Primary);
}

void preferencesPanel(Layout& l,float w) {
    l.text("pref.theme",26,68,w-52,30,tr("界面主题"),16,palette.ink,650);
    const float width=(w-76)/3;
    for(int i=0;i<3;++i) {
        const auto mode=static_cast<vc::ThemeMode>(i);
        const auto id="theme."+std::to_string(i);
        const auto label=tr(i==0?"跟随系统":i==1?"浅色":"深色");
        const float x=26+i*(width+12);
        const bool selected=mode==client.desktop.theme;
        l.ui.rect(id).position(l.left+x*l.s,l.top+106*l.s).size(width*l.s,106*l.s)
            .radius(12*l.s).border((selected?2.f:1.f)*l.s,selected?palette.accent:palette.line)
            .states(selected?palette.tint:palette.paper,palette.hover,palette.pressed)
            .accessible(eui::AccessibleRole::Radio,label).accessibleChecked(selected)
            .focusGroup("theme").activateOnFocus(true).cursor(eui::CursorShape::Hand)
            .onClick([mode]{client.desktop.theme=mode; requestUpdate();}).build();
        // Preview both surfaces together for System, independent of the currently active mode.
        const float half=(width-24)/2;
        for(int j=0;j<2;++j) {
            const auto& p=(i==2 || (i==0 && j==1))?darkPalette:lightPalette;
            const float left=x+12+j*half;
            const auto base=id+".sample."+std::to_string(j);
            l.box(base,left,120,half,52,p.canvas);
            l.box(base+".bar",left,120,half,10,navy);
            l.box(base+".card",left+5,136,half-10,30,p.paper,4);
            l.box(base+".text",left+11,144,half-26,4,p.muted,2);
            l.box(base+".fill",left+11,154,half-36,5,p.accent,2);
        }
        l.text(id+".label",x+6,175,width-12,33,label,15,selected?palette.accent:palette.ink,selected?650:500,1);
        if(selected) l.icon(id+".check",x+width-28,182,18,tickPath,palette.accent);
    }
    l.text("pref.accent",26,230,70,38,tr("配色"),16,palette.ink,550);
    const float step=(w-114)/vc::accentCount;
    for (int i=0;i<vc::accentCount;++i) {
        const auto key="accent."+std::to_string(i);
        const auto title=tr(i==0?"樱花":i==1?"葡萄":i==2?"薄荷":i==3?"晴空":"蜂蜜");
        const bool chosen=i==client.desktop.accent;
        float left=96+i*step;
        l.button(key,left,230,step-8,38,"",[i]{
            client.desktop.accent=i;
            requestUpdate();
        },true,chosen?Style::Soft:Style::Outline,title,chosen);
        const auto tone=vc::accents[i];
        l.box(key+".swatch",left+10,241,16,16,rgb(palette.dark?tone.light:tone.base),8);
        if (chosen) l.box(key+".dot",left+15,246,6,6,palette.paper,3);
        l.text(key+".name",left+27,230,step-36,38,title,13,chosen?palette.accent:palette.ink,550,1);
    }
    l.text("pref.language",26,283,178,38,tr("界面语言"),16,palette.ink,550);
    const bool idle=!client.read().running;
    l.button("pref.lang",w-286,283,260,38,languageChoices().at(client.desktop.language),chooseLanguage,idle);
    l.icon("pref.lang.arrow",w-56,293,18,downPath,palette.muted);
    l.text("pref.close",26,335,w-324,38,tr("关闭窗口时"),16,palette.ink,550);
    l.button("pref.action",w-286,335,260,38,closeChoices().at(static_cast<int>(client.desktop.closeAction)),
             chooseCloseAction,bool(client.tray));
    l.icon("pref.action.arrow",w-56,345,18,downPath,palette.muted);
    l.box("pref.rule",26,393,w-52,1,palette.line);
    l.button("pref.server",26,412,275,42,tr("服务器与音频设备"),[]{overlay.begin(Panel::Server);},idle,Style::Outline);
    l.button("pref.done",w-138,412,112,42,tr("完成"),[]{overlay.dismiss();},true,Style::Primary);
}

void effectsPanel(Layout& l,float w) {
    const bool unlocked=!client.read().running;
    auto& fx=client.options.effects;
    l.text("wet.scope",26,65,w-52,30,tr("变声输出、监听与文件生效，原声不处理"),15,palette.muted);
    const std::string names[]={tr("关闭"),tr("游戏"),tr("通话"),tr("直播")};
    const vc::Effects scenes[]={{},{true,false,false},{true,true,false},{true,true,true}};
    const float cw=(w-76)/4;
    for(int i=0;i<4;++i) {
        auto preset=scenes[i];
        bool match=preset.limiter==fx.limiter && preset.compressor==fx.compressor && preset.deEsser==fx.deEsser;
        l.button("scene."+std::to_string(i),26+i*(cw+8),110,cw,42,names[i],
                 [preset]{client.options.effects=preset;},unlocked,match?Style::Selected:Style::Outline);
    }
    auto option=[&](std::string id,float y,std::string name,std::string hint,bool vc::Effects::*field){
        l.text(id+".name",26,y,w-190,28,name,17,palette.ink,600);
        l.text(id+".note",26,y+26,w-190,25,hint,14,palette.muted);
        bool on=fx.*field;
        l.button(id,w-148,y+4,122,40,on?tr("开启"):tr("关闭"),[field]{
            auto& value=client.options.effects.*field;
            value=!value;
        },unlocked,on?Style::Selected:Style::Outline,name);
    };
    option("limiter",174,tr("限幅器"),tr("增益后平滑限制峰值"),&vc::Effects::limiter);
    option("compressor",242,tr("压缩器"),tr("减小强弱音量差"),&vc::Effects::compressor);
    option("deesser",310,tr("齿音抑制"),tr("轻柔衰减突出的高频"),&vc::Effects::deEsser);
    l.text("wet.auto",26,384,w-52,30,unlocked?tr("自动保存，适用于文件和实时变声"):tr("停止变声后可调整"),14,palette.muted);
}

void diagnosticsPanel(Layout& l,float w) {
    const auto v=client.read();
    const auto& p=v.progress;
    const auto& test=p.test;
    const bool measuring=v.streaming || v.testing || test.complete;
    const auto& h=measuring && !p.host.instance.empty()?p.host:v.connection;
    auto ms=[](double value)->std::string {
        if (!(value>=0)) return "—";
        char text[48];
        std::snprintf(text,sizeof(text),"%.1f ms",value);
        return text;
    };
    const double block=h.blockFrames/48.;
    l.text("diag.source",26,60,w-52,28,h.ready?h.modelName+"   /   "+h.device+"   ·   "+ms(block):tr("等待加载模型"),15,palette.muted);
    auto cell=[&](const std::string& id,int col,int row,const std::string& label,const std::string& value) {
        const float cw=(w-68)/3,x=26+col*(cw+8),y=104+row*80;
        l.box(id,x,y,cw,72,palette.subtle,12);
        l.text(id+".label",x+13,y+6,cw-26,25,label,14,palette.muted);
        l.text(id+".number",x+13,y+31,cw-26,32,value,18,palette.ink,600);
    };
    if(test.complete) {
        cell("p50",0,0,tr("往返")+" P50",ms(test.median));
        cell("p95",1,0,tr("往返")+" P95",ms(test.p95));
        cell("max",2,0,tr("最大往返"),ms(test.maximum));
    } else {
        cell("chunk",0,0,tr("音频分块"),block?ms(block):"—");
        cell("main",1,0,tr("输出缓冲"),v.streaming?ms(p.engine.mainQueued/48.):"—");
        cell("monitor",2,0,tr("监听缓冲"),v.streaming && !client.options.monitor.empty() && !p.monitorOffline?ms(p.engine.monitorQueued/48.):"—");
    }
    cell("roundtrip",0,1,tr("最近往返"),measuring && p.blocks?ms(p.lastMs):"—");
    cell("infer",1,1,tr("服务端推理"),measuring?ms(p.server.processing):"—");
    cell("wait",2,1,tr("服务端排队"),measuring && p.server.workerQueue>=0 && p.server.hostQueue>=0?
        ms(p.server.workerQueue+p.server.hostQueue):"—");
    std::string detail=tr("合成信号测试当前模型，不录音、不播放");
    if(v.streaming) detail=tr("输入积压")+"  "+ms(p.engine.inputQueued/48.)+"    ·    AFX  "+ms(p.afxDelayMs);
    if(v.testing) detail=tr("测速中")+"   "+std::to_string(p.blocks)+" / 40";
    if(test.complete) {
        const bool fixed=client.options.shared || h.inference.beatrice || vc::isBeatriceBackend(h.backend);
        int suggestion=0;
        if (!fixed && h.tuningAvailable && h.instance==v.connection.instance && h.backend==v.connection.backend && h.slot==v.connection.slot) {
            const double budget=std::max(test.p95/.7,test.maximum);
            for (int n:blockChoices(v)) {
                if (vc::validChunk(h.backend,n,h.hybridWideWindows) && n*128./48>=budget) {suggestion=n;break;}
            }
        }
        detail=tr("超时分块")+"  "+std::to_string(test.late)+" / 40    ·    "+
            (suggestion?tr("建议试用分块")+"  "+blockLabel(suggestion):
             test.p95>.7*block || test.late?tr("建议降低推理负载"):tr("当前分块可用"));
    }
    l.text("diag.advice",26,270,w-52,32,!v.error.empty()?v.error:detail,16,v.error.empty()?palette.ink:palette.red,600);
    l.text("diag.scope",26,306,w-52,28,tr("往返已包含服务端推理和排队，不含设备延迟"),14,palette.muted);
    l.text("diag.help",26,334,w-52,28,test.complete?tr("分块为估算值，调整后请重新测速"):tr("主输出与监听并行，缓冲分别计算"),14,palette.muted);
    if(v.testing) l.button("diag.stop",26,394,w-52,52,tr("停止"),[]{client.cancel.store(true);},true,Style::Danger);
    else l.button("diag.test",26,394,w-52,52,v.streaming?tr("停止变声后可测速"):tr("一键测速"),
        []{client.run(Job::Benchmark);},!v.running && !client.probing && v.connection.ready &&
            !v.connection.busy && !v.connection.passthrough,Style::Primary);
}

void modal(eui::Ui& ui,const eui::Screen& screen,float scale) {
    const bool close=overlay.panel==Panel::Close, keys=overlay.panel==Panel::Keys;
    const bool about=overlay.panel==Panel::About, preferences=overlay.panel==Panel::Preferences;
    const bool server=overlay.panel==Panel::Server;
    const bool inference=overlay.panel==Panel::Inference;
    const bool embedding=overlay.panel==Panel::Embedder;
    const bool test=overlay.panel==Panel::Diagnostics, effects=overlay.panel==Panel::Effects;
    const float w=test||effects?610.f:inference?700.f:server?664.f:embedding?570.f:about?674.f:close?508.f:keys?646.f:550.f,h=test?485.f:effects?440.f:inference?inferenceHeight():server?576.f:embedding?405.f:about?562.f:close?380.f:keys?548.f:preferences?482.f:430.f;
    if (inference && !overlay.weights.empty())
        scale=std::min(scale,std::max(0.1f,float(screen.height-16.f)/h));
    const auto title=tr(test?"延迟分析":effects?"输出效果":overlay.guiding()?"第一次变声":inference?"推理设置":server?"服务器与音频设备":preferences?"客户端设置":embedding?"嵌入器覆盖":about?"关于与许可证":close?"关闭 Voice Changer":keys?"全局快捷键":"编辑模型资料");
    ui.stack("modal").stackingContext().focusScope().zIndex(50).size(screen.width,screen.height)
        .accessible(eui::AccessibleRole::Dialog,title).onDismiss([]{overlay.dismiss();}).content([&]{
        const Color shade{.03f,.06f,.12f,palette.dark?.65f:.39f};
        ui.rect("shade").size(screen.width,screen.height).color(shade)
            .onClick([]{}).tabStop(false).cursor(eui::CursorShape::Arrow).build();
        Layout l{ui,scale,(screen.width-w*scale)*.5f,(screen.height-h*scale)*.5f};
        ui.rect("modal.surface").position(l.left,l.top).size(w*scale,h*scale).color(palette.paper)
            .shadow(28*scale,9*scale,{.06f,.07f,.18f,.18f}).radius(20*scale).build();
        l.text("modal.title",26,16,w-(server && !client.options.target.remote()?282:94),44,title,21,palette.ink,680);
        iconButton(l,"modal.dismiss",w-58,22,closePath,tr(preferences?"完成":about?"关闭信息窗口":"取消"),[]{overlay.dismiss();});
        if(test) diagnosticsPanel(l,w);
        else if(effects) effectsPanel(l,w);
        else if(server) serverPanel(l,w);
        else if(inference) inferencePanel(l,w);
        else if(preferences) preferencesPanel(l,w);
        else if(embedding) embedderPanel(l,w);
        else if(about) aboutPanel(l,w);
        else if(close) closePanel(l,w);
        else if(keys) shortcutsPanel(l,w);
        else detailsPanel(l,w);
    }).build();
}

// Keep only the visible rows in the UI tree, including on large model libraries.
void dropdown(eui::Ui& ui,const eui::Screen& screen,float s) {
    auto& m=overlay.menu;
    const int count=int(m.items.size());
    const float row=m.models?56.f:40.f;
    const float margin=10*s, gap=5*s;
    float width=std::max(m.anchor.w/s,m.models?390.f:154.f);
    if(!m.models) for(const auto& name:m.items) {
        float estimate=64;
        for(unsigned char c:name) if((c&0xc0)!=0x80) estimate+=c<128?9.f:17.f;
        width=std::max(width,std::min(520.f,estimate));
    }
    width=std::min(width,(screen.width-2*margin)/s);
    const float below=m.anchor.y+m.anchor.h+gap;
    const float above=m.anchor.y-gap;
    const float header=m.library.empty()?0.f:44.f;
    const float room=std::max(above,screen.height-below)-margin-header*s;
    const int limit=m.models?6:9;
    const int rows=std::min(limit,std::max(3,int((room/s-12)/row)));
    m.visible=count<=rows?count:std::max(3,int(std::min(float(limit),(room/s-50)/row)));
    const bool paged=count>m.visible;
    m.first=std::clamp(m.first,std::max(0,m.current-m.visible+1),std::min(m.current,count-m.visible));
    const float height=header+12+row*m.visible+(paged?38:0);
    const float x=std::clamp(m.anchor.x,margin,std::max(margin,screen.width-margin-width*s));
    const float y=std::clamp(below+height*s<=screen.height-margin?below:above-height*s,
                             margin,screen.height-margin-height*s);
    ui.stack("dropdown").stackingContext().focusScope().zIndex(100).size(screen.width,screen.height)
        .onDismiss([]{overlay.dismiss();}).content([&]{
        ui.rect("dropdown.shade").size(screen.width,screen.height).color({0,0,0,.035f})
            .onClick([]{overlay.dismiss();}).tabStop(false).focusable(false).cursor(eui::CursorShape::Arrow).build();
        Layout l{ui,s,x,y};
        ui.rect("dropdown.list").position(x,y).size(width*s,height*s).color(palette.paper).border(s,palette.line)
            .radius(14*s).shadow(20*s,6*s,{.06f,.07f,.18f,.18f})
            .onClick([]{}).tabStop(false).focusable(false).cursor(eui::CursorShape::Arrow)
            .onScroll([](const core::ScrollEvent& event){
                auto& menu=overlay.menu;
                const auto delta=event.y?event.y:event.pixelY;
                if(!menu.open() || !delta) return;
                menu.first=std::clamp(menu.first+(delta>0?-1:1),0,int(menu.items.size())-menu.visible);
                menu.current=std::clamp(menu.current,menu.first,menu.first+menu.visible-1);
                requestUpdate();
            }).build();
        if (header) {
            const int tabs=m.hasFamily(3)?4:3;
            const float tab=(width-12)/tabs;
            for (int k=0;k<tabs;++k) {
                l.button("family."+std::to_string(k),8+k*tab,7,tab-4,34,
                    k==0?tr("全部"):k==1?"PTH":k==2?"ONNX":"Beatrice",
                    [k]{overlay.menu.filter(k);requestUpdate();},m.hasFamily(k),m.family==k?Style::Selected:Style::Plain);
            }
        }
        for(int j=0;j<m.visible;++j) {
            const int i=m.first+j;
            const bool disabled=m.disabled(i);
            const bool selected=i==m.selected && !disabled;
            const auto id="option."+std::to_string(i);
            const float top=header+6+j*row,w=width-(paged?18:12);
            auto b=ui.rect(id);
            b.position(x+6*s,y+top*s).size(w*s,(row-2)*s).radius(9*s)
                .states(selected?palette.tint:palette.paper,disabled?palette.paper:palette.hover,disabled?palette.paper:palette.pressed)
                .accessible(eui::AccessibleRole::ListItem,m.items[i]).accessibleSelected(selected)
                .focusable(false).tabStop(false);
            if (!disabled) b.onClick([i]{overlay.choose(i);}).cursor(eui::CursorShape::Hand);
            if(m.current==i && !selected) b.border(s,disabled?palette.line:palette.accent);
            b.build();
            if(m.models) {
                const auto& model=m.voices.at(i);
                l.box(id+".badge",16,top+11,53,32,selected?palette.paper:palette.subtle,8);
                l.text(id+".slot",16,top+11,53,32,"#"+std::to_string(model.slot),14,palette.accent,600,1);
                l.text(id+".name",81,top+3,w-113,26,model.name,16,disabled?palette.muted:selected?palette.accent:palette.ink,600);
                l.text(id+".format",81,top+28,w-113,21,model.format,13,disabled?palette.red:palette.muted);
            } else l.text(id+".name",18,top,w-45,row-2,m.items[i],15,selected?palette.accent:palette.ink,selected?620:450);
            if(selected) l.icon(id+".tick",w-23,top+row/2-11,20,tickPath,palette.accent);
        }
        if(paged) {
            const float track=row*m.visible-8;
            const float thumb=std::max(18.f,track*m.visible/count);
            l.box("scroll",width-8,header+10+(track-thumb)*m.first/(count-m.visible),3,thumb,rgb(0x94b8ba),1.5f);
            l.box("page.line",10,height-42,width-20,1,palette.line);
            l.text("range",10,height-40,width-20,36,std::to_string(m.first+1)+"–"+
                   std::to_string(m.first+m.visible)+" / "+std::to_string(count),13,palette.muted,500,1);
            for(int i=0;i<2;++i) {
                const float left=i?width-42:10;
                const bool active=i?m.first+m.visible<count:m.first>0;
                const auto id=i?"next.page":"prev.page";
                ui.rect(id).position(x+left*s,y+(height-37)*s).size(32*s,32*s).radius(8*s)
                    .states(palette.paper,palette.tint,palette.subtle).accessible(eui::AccessibleRole::Button,tr(i?"下一页":"上一页"))
                    .onClick([i]{
                        auto& menu=overlay.menu;
                        menu.move(i?menu.first+2*menu.visible-1:menu.first-menu.visible);
                        requestUpdate();
                    }).disabled(!active).tabStop(false).focusable(false).build();
                l.icon(std::string(id)+".icon",left+7,height-30,18,i?downPath:"M6 15l6-6 6 6",active?palette.accent:palette.line);
            }
        }
    }).build();
}

void drawOverlays(eui::Ui& ui,const eui::Screen& screen,float scale) {
    if(scale<=0) return;
    // Fade the full-screen hit shield in place so the top edge never becomes clickable.
    const int dialog=static_cast<int>(overlay.panel);
    if(overlay.panel!=Panel::None) {
        const auto first=ui.roots().size();
        modal(ui,screen,scale);
        motion.enter(ui,first,motion.dialog!=dialog,motion.dialogPending,0,.19f);
    }
    motion.dialog=dialog;
    if(overlay.menu.open()) {
        const auto first=ui.roots().size();
        dropdown(ui,screen,scale);
        motion.enter(ui,first,!motion.menu,motion.menuPending,0,.14f);
    }
    motion.menu=overlay.menu.open();
}
