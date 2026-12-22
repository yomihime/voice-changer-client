// The pairing line is never displayed, written to preferences or passed as a command argument.
void useLanClipboard() {
    try {
        const auto* line=glfwGetClipboardString(glfwGetCurrentContext());
        if(!line || strnlen(line,vc::LanTarget::maxLine+1)>vc::LanTarget::maxLine)
            throw std::invalid_argument("Invalid remote connection");
        unsigned short port=0;
        auto target=vc::LanTarget::parse(line,port);
        overlay.error.clear();
        overlay.confirmStart=false;
        client.connectTo(std::move(target),port);
    } catch(const std::exception&) { overlay.error=tr("请复制完整的远程连接码"); }
}

void useLocalPort() {
    const auto& s=overlay.localPort;
    if(s.empty() || s.size()>5 || s.find_first_not_of("0123456789")!=std::string::npos ||
       std::stoi(s)<1 || std::stoi(s)>65535) {
        overlay.error=tr("请输入 1 到 65535 之间的端口");
        return;
    }
    overlay.error.clear();
    overlay.confirmStart=false;
    client.connectTo({},static_cast<unsigned short>(std::stoi(s)));
}

desktop::CenterLaunch centerLaunch;
std::wstring opening;
void showCenter(const wchar_t* action) {
    if(centerLaunch.active())return;
    overlay.error.clear();
    if(centerLaunch.begin(true,action,language.load()))opening=action;
    else
        overlay.error=tr("无法打开 update.exe，请重新解压完整的客户端包。");
    requestUpdate();
}

void serverPanel(Layout& l,float w) {
    const auto v=client.read();
    const auto& h=v.connection;
    const auto& actual=h.serverDevice;
    const bool lan=client.options.target.remote();
    if(!lan) {
#ifndef VC_RENDER_FIXTURE
        if(!centerLaunch.active() && GetTickCount64()>=overlay.nextProbe) {
            overlay.server=desktop::App(true).peer();
            overlay.nextProbe=GetTickCount64()+1500;
        }
#endif
        const char* label=overlay.server==desktop::Peer::Ready?"打开服务端":
            overlay.server==desktop::Peer::Missing?"下载服务端":"修复服务端";
        l.button("server.desktop",w-243,19,170,38,tr(opening==L"open" || opening==L"download"?"正在打开…":label),[]{
            if(client.options.target.remote()) return;
            showCenter(overlay.server==desktop::Peer::Ready?L"open":L"download");
        },!centerLaunch.active(),Style::Soft);
        if(opening==L"open" || opening==L"download")
            l.waiting("server.opening",w-241,61,166,palette.accent);
    }
    const bool linked=!h.instance.empty();
    const bool busy=v.running || client.probing;
    const bool active=actual.active || actual.requested || actual.ownsAudio;
    const bool shared=client.options.shared;
    const bool canEdit=!shared && linked && !busy && actual.available && !active;
    const bool canStop=!shared && linked && !busy && actual.available && (active || actual.enabled);
    auto& d=overlay.devices;
    const auto& target=client.options.target;
    const auto address=(target.secure()?"https://":"http://")+
        (lan?target.address:"127.0.0.1")+":"+client.port;
    l.box("server.banner",24,67,w-48,47,palette.subtle,10);
    l.text("server.address",37,70,366,40,address,16,palette.ink,600);
    l.text("server.status",395,70,230,40,client.probing?tr("正在连接"):linked?tr("已连接  F5"):tr("检查连接  F5"),
           15,linked?palette.green:palette.muted,600,2);
    components::InputStyle field;
    field.background=palette.subtle;field.focused=palette.paper;field.text=palette.ink;field.placeholder=palette.muted;
    field.border=palette.line;field.focusBorder=field.cursor=palette.accent;field.radius=9*l.s;field.shadow={};
    components::input(l.ui,"server.local.port").position(l.left+24*l.s,l.top+125*l.s)
        .size(92*l.s,39*l.s).style(field).fontSize(16*l.s).inset(11*l.s)
        .value(overlay.localPort).accessibleName(tr("本机端口")).placeholder("18888")
        .onChange([](const std::string& s){overlay.localPort=s.substr(0,6);overlay.error.clear();}).build();
    l.button("server.local",124,125,132,39,tr("连接本机"),useLocalPort,!v.running,Style::Outline);
    l.button("server.lan",264,125,246,39,tr("粘贴远程连接码"),useLanClipboard,!v.running,Style::Soft);
    l.button("server.refresh",518,125,122,39,tr("刷新状态"),[]{
        overlay.error.clear();overlay.confirmStart=false;client.probe();
    },!busy,Style::Outline);
    const bool plain=lan && !target.secure();
    l.text("server.tip",26,168,w-52,30,plain?tr("HTTP 不加密音频，仅限可信局域网。"):
           tr("从服务端复制连接码。公网连接需 HTTPS 和令牌。"),14,plain?palette.red:palette.muted);
    l.box("server.rule",24,207,w-48,1,palette.line);
    l.text("server.audio",26,216,331,36,tr("服务器上的音频设备"),18,palette.ink,650);
    l.text("server.state",357,216,281,36,shared?tr("仅查看"):!linked?"—":actual.active?tr("运行中"):active?tr("等待设备"):
           !actual.available?tr("仅查看"):tr("已停止"),15,actual.active?palette.green:palette.muted,600,2);

    for(int i=0;i<3;++i) {
        const int y=261+49*i;
        const auto key="server.device."+std::to_string(i);
        const auto& list=i?d.outputs:d.inputs;
        const int id=i==0?d.input:i==1?d.output:d.monitor;
        const double gain=i==0?d.inputGain:i==1?d.outputGain:d.monitorGain;
        const auto label=tr(i==0?"输入设备":i==1?"输出设备":"监听设备");
        l.text(key+".caption",26,y,96,38,label,15,palette.muted,550);
        std::vector<std::string> names;
        std::vector<int> ids;
        if(i==2){names.push_back(tr("关闭监听"));ids.push_back(-1);}
        for(const auto& device:list) {
            names.push_back(std::to_string(device.id)+"  "+device.name);
            ids.push_back(device.id);
        }
        const auto it=std::find(ids.begin(),ids.end(),id);
        const int sel=it==ids.end()?-1:int(it-ids.begin());
        l.button(key,126,y,337,38,sel<0?tr("选择设备"):names[sel],[i,sel,names,ids]{
            menuChoice(names,sel,[i,ids](int index){
                auto& a=overlay.devices;
                (i==0?a.input:i==1?a.output:a.monitor)=ids.at(index);
                overlay.confirmStart=false;
            });
        },canEdit && !names.empty(),Style::Outline,label);
        const int pct=int(std::round(std::clamp(gain,0.,10.)*100));
        for(int step:{-1,1}) {
            l.button(key+(step<0?".less":".more"),step<0?476:601,y,38,38,step<0?"−":"+",[i,pct,step]{
                auto& a=overlay.devices;
                (i==0?a.inputGain:i==1?a.outputGain:a.monitorGain)=std::clamp(pct+5*step,0,1000)/100.;
                overlay.confirmStart=false;
            },canEdit && id>=0 && (step<0?pct>0:pct<1000),Style::Outline);
        }
        l.text(key+".gain",516,y,82,38,id<0?"—":std::to_string(pct)+"%",15,palette.ink,550,1);
    }
    const bool beatrice=vc::isBeatriceBackend(h.backend);
    if(beatrice && canEdit) d.rate=48000;
    l.text("server.rate.label",26,411,100,38,tr("采样率"),15,palette.muted);
    l.button("server.rate",126,411,165,38,std::to_string(d.rate)+" Hz",[official=h.backend=="official"]{
        std::vector<int> rates={16000,32000,44100,48000,96000};
        if(!official) rates.push_back(192000);
        std::vector<std::string> names;
        int selected=-1;
        for(int r:rates) {
            if(r==overlay.devices.rate) selected=int(names.size());
            names.push_back(std::to_string(r)+" Hz");
        }
        menuChoice(names,selected,[rates](int i){overlay.devices.rate=rates.at(i);overlay.confirmStart=false;});
    },canEdit && !beatrice,Style::Outline);
    l.text("server.chunk.label",321,411,125,38,tr("音频分块"),15,palette.muted);
    l.button("server.chunk",455,411,184,38,d.chunk>0?std::to_string(d.chunk)+" × 128":"—",[backend=h.backend]{
        std::vector<int> chunks;
        std::vector<std::string> names;
        int selected=-1;
        for(int k:{8,16,24,32,40,48,60,75,90,120,150,188,256,375}) {
            if(k<vc::minimumChunk(backend)) continue;
            if(k==overlay.devices.chunk) selected=int(names.size());
            chunks.push_back(k);
            names.push_back(std::to_string(k)+" × 128");
        }
        menuChoice(names,selected,[chunks](int i){overlay.devices.chunk=chunks.at(i);overlay.confirmStart=false;});
    },canEdit && !beatrice,Style::Outline);

    std::string hint=tr("启动会使用服务器的麦克风与输出，关闭客户端后仍会继续。");
    if(!overlay.error.empty()) hint=overlay.error;
    else if(!v.error.empty()) hint=userError(v.error);
    else if(shared) hint=tr("请先退出共享模式，再控制服务端音频");
    else if(busy) hint=tr("正在等待服务器确认设备状态");
    else if(!linked) hint=tr("请先连接服务器");
    else if(!actual.available) hint=lan?tr("请检查服务端是否允许远程控制服务器音频"):tr("服务端不支持设备控制");
    else if(!actual.error.empty()) hint=actual.error;
    else if(!h.ready && !canStop) hint=tr("请先加载模型");
    else if(overlay.confirmStart) hint=tr("请核对服务器上的输入和输出，再次点击确认启动。");
    l.text("server.hint",26,459,w-52,37,hint,14,overlay.error.empty() && v.error.empty()?palette.muted:palette.red);
    l.button("server.stop",24,511,200,42,tr("停止并返回客户端"),[]{
        overlay.confirmStart=false;client.run(Job::ServerStop);
    },canStop,Style::Danger);
    l.button("server.start",236,511,258,42,overlay.confirmStart?tr("确认启动服务器音频"):tr("启动服务器音频"),[]{
        if(!overlay.confirmStart){overlay.confirmStart=true;return;}
        overlay.confirmStart=false;client.run(Job::ServerStart,{},overlay.devices);
    },canEdit && h.ready && d.input>=0 && d.output>=0 && !h.passthrough,Style::Primary);
    l.button("server.done",506,511,134,42,tr("完成"),[]{overlay.dismiss();},true,Style::Outline);
}
