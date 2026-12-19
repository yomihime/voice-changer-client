void drawAfx(Layout& l,float w,const View& v) {
    using Route=vc::AfxSettings::Route;
    using Mode=vc::AfxSettings::Mode;
    auto& fx=client.options.afx;
    const bool soft=fx.mode==Mode::Soft, standard=fx.mode==Mode::Standard;
    const bool input=fx.route!=Route::Output, output=fx.route!=Route::Input;
    const bool both=input && output, idle=!v.running;
    const float side=(w-18)/2, x=side+18;
    // Installation changes require restarting the client. Avoid disk access
    // on every redraw, especially when displaying a running session.
    static const auto availability=[]{
        std::array<bool,5> modes{};
        vc::AfxSettings s;
        for(int i=0;i<4;++i) {
            s.rate=(i&1)?48000:16000;
            s.dereverb=(i&2)!=0;
            modes[i]=vc::afxInstalled(s);
        }
        s.route=Route::Output;
        modes[4]=vc::afxInstalled(s);
        return modes;
    }();
    using Stage=vc::AfxStage;
    const auto stage=client.afxDownload.stage();
    const bool canCancel=stage==Stage::Downloading || stage==Stage::Verifying;
    const bool busy=canCancel || stage==Stage::Cancelling || stage==Stage::Opening;
    const bool installed=(!input || availability[(fx.useDereverb()?2:0)+(fx.inputRate()==48000)]) &&
                         (!output || availability[4]);
    const bool broadcast=endpointName(v,client.options.input,true,false).find("NVIDIA Broadcast")!=std::string::npos;
    l.box("afx.card",0,0,side,420,palette.paper,17,true);
    l.text("afx.title",20,14,side-40,40,"NVIDIA Audio Effects",21,palette.ink,650);
    l.text("afx.name",20,70,side-150,38,tr("实时降噪"),18,palette.ink,600);
    l.button("afx.toggle",side-124,69,104,38,fx.enabled?tr("开启"):tr("关闭"),[]{
        auto& f=client.options.afx;
        f.enabled=!f.enabled;
        if(f.enabled && f.route!=Route::Output) client.options.processing.denoise=false;
    },idle&&(installed||fx.enabled),fx.enabled?Style::Primary:Style::Outline);
    l.text("afx.where",20,123,side-40,28,tr("处理位置"),15,palette.muted);
    const float cell=(side-52)/3;
    for(int i=0;i<3;++i) {
        const auto label=i==0?tr("仅输入"):i==1?tr("仅输出"):tr("输入＋输出");
        const bool active=i==int(fx.route);
        l.button("afx.route."+std::to_string(i),20+(cell+6)*i,155,cell,40,label,[i]{
            auto& f=client.options.afx;
            f.route=static_cast<Route>(i);
            if(f.enabled && i!=1) client.options.processing.denoise=false;
        },idle&&(!soft||i==0),active?Style::Primary:Style::Outline,i==2?label+" · "+tr("非常不推荐"):label,active);
    }
    l.text("afx.route.note",20,201,side-40,28,both?tr("非常不推荐 · 延迟叠加，轻声可能丢失"):
        soft?tr("轻声保护仅用于麦克风输入"):input?tr("推荐在变声前处理麦克风噪声"):tr("仅处理变声结果，固定 48 kHz"),14,both?palette.red:palette.muted,550);
    l.text("afx.route.warn",20,231,side-40,26,broadcast&&input?tr("请避免与 Broadcast 降噪叠加"):
        soft?tr("建议关闭噪声门以保留轻声"):both?tr("输出端固定使用 48 kHz"):tr("输入＋输出 · 非常不推荐"),14,broadcast&&input?palette.red:palette.muted);
    l.box("afx.rule",20,268,side-40,1,palette.line);
    // Probe the driver independently of the optional SDK. Never fetch a
    // page or executable on startup, device detection or settings changes.
    static auto scan=std::async(std::launch::async,vc::afxDevices);
    static std::vector<vc::AfxDevice> devices;
    if(scan.valid()) {
        if(scan.wait_for(std::chrono::milliseconds(0))==std::future_status::ready) devices=scan.get();
        else requestUpdate();
    }
    const auto installer=vc::afxInstaller(devices,fx.gpu);
    const bool direct=!installer.empty();
    const auto card=direct ? devices[fx.gpu<0?0:fx.gpu].name : std::string{};
    l.text("afx.installed",20,280,side-40,27,installed?tr("已检测到运行包"):
        scan.valid()?tr("正在查找设备"):direct?card:tr("未找到匹配的运行包"),15,
        installed?palette.green:palette.muted,600);
    const int percent=client.afxDownload.percent();
    const auto hint=[&]() -> std::string {
        switch(stage) {
        case Stage::Downloading: return tr("正在下载")+"  "+std::to_string(percent)+"%";
        case Stage::Verifying: return tr("正在验证 NVIDIA 签名");
        case Stage::Opening: return tr("正在打开安装程序");
        case Stage::Cancelling: return tr("正在取消下载");
        case Stage::Cancelled: return tr("已取消下载");
        case Stage::Opened: return tr("请在安装完成后重启客户端");
        case Stage::NetworkError: return tr("下载失败，请重试或到官网选包");
        case Stage::StorageError: return tr("请检查下载目录权限和磁盘空间");
        case Stage::Untrusted: return tr("安全验证失败，未打开安装包");
        case Stage::OpenError: return tr("未能打开，请查看下载目录中的 NVIDIA AFX");
        default: return direct?tr("将打开官方安装界面，由你确认条款"):
            devices.size()>1?tr("请先选择 GPU 或到官网选包"):tr("按显卡型号安装 Audio Effects SDK 后重启");
        }
    };
    l.text("afx.hint",20,308,side-40,27,hint(),13,stage>=Stage::NetworkError?palette.red:palette.muted);
    if(busy) {
        l.box("afx.track",20,337,side-40,4,palette.line,2);
        if(percent) l.box("afx.fill",20,337,(side-40)*percent/100.f,4,palette.accent,2);
    }
    const auto open=[](const wchar_t* url){
        if(reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",url,nullptr,nullptr,SW_SHOWNORMAL))<=32)
            client.update([](View& u){u.error=tr("无法打开 NVIDIA 下载页");});
    };
    if(busy) l.button("afx.cancel",20,351,side-158,44,tr("取消下载"),
        []{client.afxDownload.cancel();},canCancel,Style::Outline);
    else if(direct) l.button("afx.download",20,351,side-158,44,tr("下载并打开安装程序"),
        [device=devices[fx.gpu<0?0:fx.gpu]]{
            client.afxDownload.start(device,[]{requestUpdate();});
        },true,Style::Primary);
    l.button("afx.website",direct?side-130:20,351,direct?110:side-40,44,
        direct?tr("官网选包"):tr("前往 NVIDIA 下载"),[open]{
            open(L"https://www.nvidia.com/en-us/geforce/broadcasting/broadcast-sdk/resources/");
        },true,Style::Soft);

    l.box("afx.params",x,0,side,420,palette.paper,17,true);
    for(int i=0;i<3;++i) {
        const bool chosen=i==int(fx.mode);
        const auto name=i==0?tr("标准"):i==1?tr("轻声保护"):tr("强力降噪");
        l.button("afx.mode."+std::to_string(i),x+20+(cell+6)*i,17,cell,39,name,[i]{
            client.options.afx.mode=static_cast<Mode>(i);
        },idle&&(i!=1||!output),chosen?Style::Primary:Style::Outline,
          i==1&&output?tr("轻声保护仅用于麦克风输入"):name,chosen);
    }
    if(standard) {
        l.text("afx.strength",x+20,66,side-124,32,tr("降噪强度"),16,palette.ink,600);
        l.text("afx.value",w-103,66,82,32,std::to_string(fx.strength)+"%",17,palette.accent,650,2);
        components::SliderStyle style;
        style.track=palette.line; style.fill=style.knob=palette.accent;
        components::slider(l.ui,"afx.mix").position(l.left+(x+20)*l.s,l.row(101,32))
            .size((side-40)*l.s,32*l.s).range(1,100).step(1).value(float(fx.strength)).style(style)
            .disabled(!idle&&!v.streaming).onChange([](float value){
                client.afxStrength=client.options.afx.strength=int(std::lround(value));
                requestUpdate();
            }).build();
    } else {
        l.text("afx.strategy",x+20,68,side-40,32,soft?tr("分频自适应"):tr("降噪强度")+"   100%",16,palette.ink,600);
        l.text("afx.explain",x+20,102,side-40,30,soft?tr("保留耳语、气声和呼吸声"):tr("优先压低杂音，轻声可能变弱"),14,palette.muted);
    }
    auto row=[&](std::string id,float y,std::string label,std::string text,Action fn,bool available) {
        l.text(id+".title",x+20,y,111,38,label,15,palette.ink,500);
        l.button(id,x+130,y,side-150,38,text,fn,available&&idle,Style::Outline);
    };
    row("afx.rate",154,tr("输入模式"),!input?"—":fx.inputRate()==16000?tr("低延迟 · 16 kHz"):tr("全频 · 48 kHz"),[]{
        menuChoice({tr("低延迟 · 16 kHz"),tr("全频 · 48 kHz")},client.options.afx.rate==16000?0:1,
            [](int i){client.options.afx.rate=i?48000:16000;});
    },input&&!soft);
    row("afx.room",206,tr("输入去混响"),!input?"—":fx.useDereverb()?tr("开启"):tr("关闭"),[]{
        auto& room=client.options.afx.dereverb;room=!room;
    },input&&!soft);
    row("afx.gpu",258,"GPU",scan.valid()?tr("正在查找设备"):fx.gpu<0?tr("自动"):"GPU "+std::to_string(fx.gpu),[]{
        std::vector<std::string> names{tr("自动")};
        for(const auto& device:devices)
            names.push_back("GPU "+std::to_string(names.size()-1)+" · "+device.name);
        menuChoice(std::move(names),client.options.afx.gpu+1,[](int i){client.options.afx.gpu=i-1;});
    },!busy && !scan.valid() && (!devices.empty() || fx.gpu>=0));
    const auto& p=v.progress;
    const bool active=v.streaming && p.phase=="running" && p.afxDelayMs>0;
    const double expected=(input?(fx.inputRate()==16000?41.25:70):0)+(output?70:0);
    l.box("afx.readout",x+20,315,side-40,85,palette.tint,12);
    char value[64];
    std::snprintf(value,sizeof value,"%.2f ms",active?p.afxDelayMs:expected);
    l.text("afx.latency",x+35,324,side-70,30,tr("预计附加延迟")+"   "+value,16,palette.accent,600);
    std::snprintf(value,sizeof value,"%.2f ms",p.afxBlockMs);
    l.text("afx.cost",x+35,358,side-70,28,active?tr("上个分块耗时")+"   "+value:output?tr("轻声保护仅用于麦克风输入"):standard?tr("变声中可实时调整强度"):tr("停止变声后可切换模式"),14,palette.muted);
}
