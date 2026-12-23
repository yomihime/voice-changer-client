// License texts are compiled from the checkout and pinned dependency sources.
const std::vector<std::string>& noticeLines(int index) {
    static const auto documents=[] {
        std::string mit=notices::project;
        auto start=mit.find("Permission is hereby granted");
        auto json=std::string("MIT License\n\nCopyright (c) 2013 - 2025 Niels Lohmann <https://nlohmann.me>\n\n")
            +mit.substr(start,mit.find("MIT License",start)-start);
        std::vector<const char*> texts={notices::project,notices::eui,notices::audio,json.c_str(),notices::glfw};
        for(const auto& notice:notices::extra)texts.push_back(notice.text);
        std::vector<std::vector<std::string>> pages(texts.size());
        for(size_t i=0;i<pages.size();++i) {
            std::istringstream in(texts[i]);
            std::string row;
            while(std::getline(in,row)) {
                if(!row.empty() && row.back()=='\r') row.pop_back();
                // Uppercase license disclaimers take more room than ordinary prose.
                const size_t columns=row.find_first_of("abcdefghijklmnopqrstuvwxyz")==std::string::npos?62:80;
                while(row.size()>columns) {
                    auto at=row.rfind(' ',columns);
                    if(at==std::string::npos || at==0) at=columns;
                    while(at && (row[at]&0xc0)==0x80) --at;
                    pages[i].push_back(row.substr(0,at));
                    row.erase(0,at+(row[at]==' '));
                }
                pages[i].push_back(row);
            }
        }
        return pages;
    }();
    return documents.at(index);
}

void guidePanel(Layout& l,float w) {
    const auto v=client.read();
    const auto& h=v.connection;
    const bool online=!h.instance.empty(), idle=!v.running;
    auto step=[&](int i,const std::string& title,const std::string& hint,const std::string& action,Action go) {
        const auto id="guide."+std::to_string(i);
        const float y=211.f+(i-1)*78.f;
        l.box(id+".row",24,y,w-48,70,palette.subtle,12);
        l.text(id+".title",40,y+5,w-210,30,std::to_string(i)+"   "+title,16,palette.ink,650);
        l.text(id+".hint",40,y+34,w-210,29,hint,13.5f,palette.muted);
        l.button(id, w-160,y+16,120,38,action,go,idle,Style::Outline);
    };
    step(1,tr(online?"已连接服务":"连接服务"),
         tr(online?"保持服务运行。可在连接设置中切换服务器。":"启动 Server，核对端口。跨电脑请粘贴连接码。"),
         tr("连接设置"),[]{overlay.begin(Panel::Server);});
    step(2,tr(online && h.ready?"音色已就绪":"选择音色"),
         tr(online && h.ready?"直接使用当前音色，或在模型设置中切换。":
            client.options.target.remote() || client.options.shared?
            "选择已有模型。导入请在服务端电脑操作。":"在「模型管理」导入可信模型，选中后按 F6。"),
         tr("模型设置"),[]{overlay.dismiss();client.settings();});
    step(3,tr("选择麦克风和主输出"),
         tr("耳机监听可选。点击开始后才会开启麦克风。"),
         tr("实时变声"),[]{overlay.dismiss();client.setMode(true);});
    const auto hint=!idle?tr("请先停止转换"):online?
        tr("从顶栏的「关于」可再次打开快速入门。"):tr("服务就绪后按 F5 重试，或检查连接设置。");
    l.text("guide.status",26,449,w-224,37,overlay.error.empty()?hint:overlay.error,
           14,overlay.error.empty()?palette.muted:palette.red);
    l.button("guide.refresh",w-187,449,163,37,client.probing?tr("正在连接"):tr("检查连接  F5"),
             []{overlay.error.clear();client.probe();},idle && !client.probing,Style::Soft);
}

void aboutPanel(Layout& l,float w) {
    static const auto release=product::appRelease(desktop::imageDirectory(),"client");
    const auto& version=release.version;
    auto label=version.empty()?tr("开发版"):"v"+version;
    if(!release.date.empty()) label+="   ·   "+release.date;
    l.box("info.hero",24,65,w-48,86,navy,12);
    if(overlay.aboutLogo) l.ui.image("info.logo").stream(overlay.aboutLogo)
        .position(l.left+40*l.s,l.top+78*l.s).size(60*l.s,60*l.s).contain().build();
    l.text("info.brand",112,74,w-156,32,"Voice Changer Client",21,mint,700);
    l.text("info.runtime",112,108,w-150,28,label+"   ·   Windows x64   ·   WASAPI",14,white);
    const std::string tabs[]={tr("产品信息"),tr("许可协议"),tr("第三方组件"),tr("快速入门")};
    const float edges[]={24,170,315,504,658};
    for(int i=0;i<Overlay::tabCount;++i) {
        const bool current=overlay.infoTab==i;
        l.button("info.tab."+std::to_string(i),edges[i],162,edges[i+1]-edges[i]-8,36,tabs[i],
            [i]{overlay.selectTab(i);},true,current?Style::Soft:Style::Outline,{},current);
    }
    if(!overlay.infoTab) {
        auto v=client.read();
        const auto& h=v.connection;
        const bool connected=!h.instance.empty();
        const auto server=product::version(h.serverVersion),engine=product::version(h.engineVersion);
        auto name=product::engineLabel(h);
        if(name=="unknown") name="—";
        const auto link=connected?tr(h.remoteHost?"远程连接":"本机连接"):tr("未连接服务");
        const auto backend=connected?name+(engine.empty()?"":"  "+engine):"—";
        const auto device=connected?product::computeLabel(h):"—";
        l.box("info.state",24,211,w-48,110,palette.subtle,12);
        auto row=[&](int i,const std::string& title,const std::string& value) {
            l.text("info.key"+std::to_string(i),42,218+32.f*i,165,32,title,14,palette.muted);
            l.text("info.value"+std::to_string(i),208,218+32.f*i,w-255,32,value,14,palette.ink,550,2);
        };
        row(0,"Server",link+(connected && !server.empty()?"   ·   "+server:""));
        row(1,tr("推理引擎"),backend);
        row(2,tr("推理设备"),device);
        l.text("info.credit",26,328,w-52,30,"如月怜 (yomihime)   ·   Based on VCClient by w-okada",14,palette.muted,500);
        const std::string titles[]={"GitHub","Client","Hybrid",tr("使用指南"),tr("反馈问题")};
        const float edges[]={24,130,234,342,494,658};
        for(int i=0;i<5;++i)
            l.button("info.link."+std::to_string(i),edges[i],364,edges[i+1]-edges[i]-8,38,titles[i],[i]{
                if(reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",product::url(i,language.load()),nullptr,nullptr,SW_SHOWNORMAL))<=32)
                    overlay.infoFeedback=tr("无法打开浏览器");
            });
        l.text("info.note",26,407,w-52,32,tr("模型和权重遵循各自的许可条款。"),13,palette.muted);
        l.button("info.copy",24,449,228,37,tr("复制诊断信息"),[]{
            overlay.error.clear();
            const auto current=client.read();
            const auto& p=current.progress;
            const auto report=product::diagnostics(release.version,current.connection,client.options.shared,
                !current.error.empty() || !p.commandError.empty(),p.overloaded,p.monitorOffline);
            glfwGetError(nullptr);
            glfwSetClipboardString(glfwGetCurrentContext(),report.c_str());
            overlay.infoFeedback=tr(glfwGetError(nullptr)==GLFW_NO_ERROR?"已复制诊断信息":"无法复制，请重试");
        },true,Style::Soft);
        l.text("info.status",266,449,w-292,37,!overlay.error.empty()?overlay.error:
               overlay.infoFeedback.empty()?tr("仅复制版本与状态，不会上传。"):overlay.infoFeedback,14,palette.muted);
    } else if(overlay.guiding()) {
        guidePanel(l,w);
    } else {
    std::vector<std::string> titles={tr("项目许可")+"   ·   MIT","EUI-NEO  6daac64   ·   Apache-2.0",
        "miniaudio  0.11.25   ·   Unlicense / MIT-0","nlohmann/json  3.12.0   ·   MIT","GLFW  3.4   ·   zlib"};
    if(overlay.infoTab==2) {
        for(const auto& notice:notices::extra)titles.emplace_back(notice.title);
        titles.erase(titles.begin());
        l.button("info.choose",24,208,w-48,36,"",[titles]{
            menuChoice(titles,overlay.notice-1,[](int i){overlay.notice=i+1;overlay.page=0;});
        },true,Style::Outline,titles.at(overlay.notice-1));
        l.text("info.name",40,208,w-108,36,titles.at(overlay.notice-1),14,palette.ink,600);
        l.icon("info.dropdown",w-57,217,17,downPath,palette.muted);
    } else l.text("info.project",27,208,w-56,36,titles[0],15,palette.ink,600);
    const auto& lines=noticeLines(overlay.notice);
    constexpr int perPage=9;
    const int last=std::max(0,(int(lines.size())-1)/perPage);
    overlay.page=std::clamp(overlay.page,0,last);
    l.box("info.document",24,251,w-48,181,palette.subtle,12);
    for(int i=0;i<perPage;++i) {
        const int at=overlay.page*perPage+i;
        if(at>=int(lines.size())) break;
        l.text("info.row."+std::to_string(i),39,256+i*19,w-78,19,lines[at],12.6f,palette.ink);
    }
    l.text("info.note",26,432,w-52,28,overlay.error.empty()?tr("模型和权重遵循各自的许可条款。"):overlay.error,
           13,overlay.error.empty()?palette.muted:palette.red);
    l.button("info.previous",24,462,156,36,tr("上一页"),[]{--overlay.page;},overlay.page>0);
    l.text("info.pages",183,462,90,36,std::to_string(overlay.page+1)+" / "+std::to_string(last+1),14,palette.muted,550,1);
    l.button("info.next",276,462,156,36,tr("下一页"),[]{++overlay.page;},overlay.page<last);
    }
    l.button("info.manage",24,506,180,36,tr(opening==L"manage"?"正在打开…":"应用管理"),
             []{showCenter(L"manage");},!centerLaunch.active(),Style::Soft);
    l.button("info.check",214,506,298,36,tr(opening==L"check"?"正在打开…":"检查更新与选择通道"),
             []{showCenter(L"check");},!centerLaunch.active());
    if(opening==L"manage")l.waiting("info.opening",26,547,176,palette.accent);
    if(opening==L"check")l.waiting("info.opening",216,547,294,palette.accent);
    l.button("info.ok",w-146,506,122,36,tr("确定"),[]{overlay.dismiss();},true,Style::Primary);
}
