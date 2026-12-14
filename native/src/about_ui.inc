// License texts are compiled from the checkout and pinned dependency sources.
const std::vector<std::string>& noticeLines(int index) {
    static const auto documents=[] {
        std::array<std::vector<std::string>,5> pages;
        std::string mit=notices::project;
        auto start=mit.find("Permission is hereby granted");
        auto json=std::string("MIT License\n\nCopyright (c) 2013 - 2025 Niels Lohmann <https://nlohmann.me>\n\n")
            +mit.substr(start,mit.find("MIT License",start)-start);
        const char* texts[]={notices::project,notices::eui,notices::audio,json.c_str(),notices::glfw};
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

void aboutPanel(Layout& l,float w) {
    auto v=client.read();
    const auto& h=v.connection;
    l.box("info.hero",24,68,w-48,88,navy,12);
    if(overlay.aboutLogo) l.ui.image("info.logo").stream(overlay.aboutLogo)
        .position(l.left+40*l.s,l.top+82*l.s).size(60*l.s,60*l.s).contain().build();
    l.text("info.brand",112,77,w-155,32,"Voice Changer   /   Native",20,mint,700);
    std::string connection=h.instance.empty()?tr("未连接服务"):h.backend+"   "+h.device;
    l.text("info.runtime",112,111,w-155,30,"Windows x64   ·   WASAPI   ·   Host API v1   ·   "+connection,13,white);
    std::vector<std::string> titles={tr("项目许可")+"   ·   MIT","EUI-NEO  6daac64   ·   Apache-2.0",
        "miniaudio  0.11.25   ·   Unlicense / MIT-0","nlohmann/json  3.12.0   ·   MIT","GLFW  3.4   ·   zlib"};
    l.button("info.choose",24,170,w-48,40,"",[titles]{
        menuChoice(titles,overlay.notice,[](int i){overlay.notice=i;overlay.page=0;});
    },true,Style::Outline,titles.at(overlay.notice));
    l.text("info.name",40,170,w-108,40,titles.at(overlay.notice),15,palette.ink,600);
    l.icon("info.dropdown",w-57,181,17,downPath,palette.muted);
    const auto& lines=noticeLines(overlay.notice);
    constexpr int perPage=10;
    const int last=std::max(0,(int(lines.size())-1)/perPage);
    overlay.page=std::clamp(overlay.page,0,last);
    l.box("info.document",24,221,w-48,206,palette.subtle,12);
    for(int i=0;i<perPage;++i) {
        const int at=overlay.page*perPage+i;
        if(at>=int(lines.size())) break;
        l.text("info.row."+std::to_string(i),39,229+i*19,w-78,19,lines[at],12.6f,palette.ink);
    }
    l.text("info.note",26,431,w-52,30,overlay.error.empty()?tr("模型和权重遵循各自的许可条款。"):overlay.error,
           13,overlay.error.empty()?palette.muted:palette.red);
    l.button("info.previous",24,462,156,36,tr("上一页"),[]{--overlay.page;},overlay.page>0);
    l.text("info.pages",183,462,90,36,std::to_string(overlay.page+1)+" / "+std::to_string(last+1),14,palette.muted,550,1);
    l.button("info.next",276,462,156,36,tr("下一页"),[]{++overlay.page;},overlay.page<last);
    l.button("info.manage",24,506,180,36,tr("应用管理"),[]{showCenter(L"manage");},true,Style::Soft);
    l.button("info.check",214,506,218,36,tr("检查更新"),[]{showCenter(L"check");});
    l.button("info.ok",w-146,506,122,36,tr("确定"),[]{overlay.dismiss();},true,Style::Primary);
}
