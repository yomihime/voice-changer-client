// All coordinates use the same scale, palette and text metrics as Layout.
// Menus are composed last, so they stay over an open settings panel.
constexpr auto tickPath="M5 12l4 4 10-10";
constexpr auto downPath="M6 9l6 6 6-6";
constexpr auto closePath="M6 6l12 12M6 18L18 6";
constexpr auto trayPath="M4 14v5h16v-5M12 3v11M7 9l5 5 5-5";
constexpr auto exitPath="M12 3v9M6 6a9 9 0 1 0 12 0";

void iconButton(Layout& l,std::string id,float x,float y,const char* svg,std::string name,Action action,bool enabled=true) {
    l.button(id,x,y,32,32,"",std::move(action),enabled,Style::Plain,name);
    l.icon(id+".icon",x+7,y+7,18,svg,enabled?ink:muted);
}

void closePanel(Layout& l,float width) {
    const bool exit=overlay.close==vc::CloseAction::Exit;
    for(int i=0;i<2;++i) {
        const auto id=i?"close.exit":"close.tray";
        const float y=76+i*86.f,w=width-52;
        const bool selected=(i==int(exit));
        const auto title=tr(i?"退出客户端":"最小化到系统托盘");
        const auto tip=tr(i?"停止变声并保存录音，服务端继续运行。":"变声、录音和快捷键将继续运行。");
        const auto color=i?red:accent;
        const auto bg=i?rgb(0xfff2f4):tint;
        l.ui.rect(id).position(l.left+26*l.s,l.top+y*l.s).size(w*l.s,76*l.s).radius(12*l.s)
            .border((selected?1.7f:1.f)*l.s,selected?color:line)
            .states(selected?bg:paper,bg,bg)
            .accessible(eui::AccessibleRole::Radio,title+"  "+tip).accessibleChecked(selected)
            .focusGroup("close.action").activateOnFocus(true)
            .onClick([i]{overlay.close=i?vc::CloseAction::Exit:vc::CloseAction::Tray;requestUpdate();}).build();
        l.icon(std::string(id)+".icon",42,y+24,26,i?exitPath:trayPath,selected?color:muted);
        l.text(std::string(id)+".label",81,y+8,w-93,30,title,17,selected?color:ink,650);
        l.ui.text(std::string(id)+".desc").position(l.left+81*l.s,l.top+(y+36)*l.s).size((w-95)*l.s,35*l.s)
            .text(tip).fontSize(14.6f*l.s).color(muted).maxLines(2).build();
        l.box(std::string(id)+".radio",width-65,y+28,20,20,selected?color:paper,10,!selected);
        if(selected) l.icon(std::string(id)+".tick",width-63,y+30,16,tickPath,paper);
    }
    const auto check=tr("记住我的选择（可在托盘菜单修改）");
    l.ui.rect("remember").position(l.left+24*l.s,l.top+249*l.s).size((width-48)*l.s,40*l.s)
        .states(paper,subtle,tint).radius(8*l.s).accessible(eui::AccessibleRole::CheckBox,check)
        .accessibleChecked(overlay.remember).onClick([]{overlay.remember=!overlay.remember;requestUpdate();}).build();
    l.box("remember.box",30,260,18,18,overlay.remember?accent:paper,5,!overlay.remember);
    if(overlay.remember) l.icon("remember.tick",31,261,16,tickPath,paper);
    l.text("remember.label",58,249,width-86,40,check,14,muted,500);
    l.box("confirm.line",26,298,width-52,1,line);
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
    field.background=subtle; field.focused=paper; field.text=ink; field.placeholder=muted;
    field.border=line; field.focusBorder=field.cursor=accent; field.radius=9*l.s; field.shadow={};
    for(int i=0;i<2;++i) {
        const auto id=i?"details.desc":"details.name";
        const auto label=tr(i?"描述":"名称");
        const float y=i?161.f:68.f;
        l.text(std::string(id)+".caption",26,y,width-52,29,label,15,ink,550);
        components::input(l.ui,id).position(l.left+26*l.s,l.top+(y+32)*l.s)
            .size((width-52)*l.s,(i?133:44)*l.s).style(field).fontSize(17*l.s).inset(12*l.s)
            .value(i?overlay.description:overlay.name).accessibleName(label)
            .placeholder(tr(i?"添加描述":"填写名称")).multiline(i!=0).scrollbar(i!=0)
            .onChange([i](const std::string& text){
                (i?overlay.description:overlay.name)=text;
                overlay.error.clear();
            }).build();
    }
    l.text("details.warning",26,329,width-52,30,overlay.error,14,red);
    l.button("details.cancel",width-252,365,102,42,tr("取消"),[]{overlay.dismiss();});
    l.button("details.confirm",width-138,365,112,42,tr("确定"),commitDetails,true,Style::Primary);
}

void shortcutsPanel(Layout& l,float width) {
    static const auto mods=vc::Hotkeys::choices(true);
    static const auto keys=vc::Hotkeys::choices(false);
    const auto lang=client.desktop.language;
    const bool writable=client.hotkeys && client.hotkeys->writable();
    for(int i=0;i<int(overlay.keys.size());++i) {
        const auto id="binding."+std::to_string(i);
        const float y=70+i*47.f;
        const auto action=vc::Hotkeys::actionName(i,lang);
        auto chord=overlay.keys[i];
        l.text(id+".name",26,y,width-391,38,action,15,ink,550);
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
            l.text(key+".value",x+12,y,w-38,38,label,14,value?ink:muted,500);
            l.icon(key+".arrow",x+w-25,y+11,16,downPath,muted);
        }
        iconButton(l,id+".clear",width-58,y+3,closePath,tr("清除绑定")+"  "+action,[i]{
            overlay.keys[i]=0; overlay.error.clear();
        },chord && writable);
    }
    l.text("keys.tip",26,445,width-52,32,overlay.error.empty()?tr("切换到其他应用时，快捷键仍然生效"):overlay.error,
           14,overlay.error.empty()?muted:red);
    l.button("keys.cancel",width-252,486,102,42,tr("取消"),[]{overlay.dismiss();});
    l.button("keys.save",width-138,486,112,42,tr("保存"),[]{
        auto bindings=overlay.keys;
        for(auto& chord:bindings) if(!HIWORD(chord)) chord=0;
        overlay.error=client.hotkeys->apply(bindings,client.desktop.language);
        if(overlay.error.empty()) overlay.dismiss();
    },writable,Style::Primary);
}

void modal(eui::Ui& ui,const eui::Screen& screen,float scale) {
    const bool close=overlay.panel==Panel::Close, keys=overlay.panel==Panel::Keys;
    const float w=close?508.f:keys?646.f:550.f,h=close?380.f:keys?548.f:430.f;
    const auto title=tr(close?"关闭 Voice Changer":keys?"全局快捷键":"编辑模型资料");
    ui.stack("modal").stackingContext().focusScope().zIndex(50).size(screen.width,screen.height)
        .accessible(eui::AccessibleRole::Dialog,title).onDismiss([]{overlay.dismiss();}).content([&]{
        const Color shade{.06f,.07f,.16f,.39f};
        ui.rect("shade").size(screen.width,screen.height).color(shade)
            .onClick([]{}).tabStop(false).cursor(eui::CursorShape::Arrow).build();
        Layout l{ui,scale,(screen.width-w*scale)*.5f,(screen.height-h*scale)*.5f};
        ui.rect("modal.surface").position(l.left,l.top).size(w*scale,h*scale).color(paper)
            .shadow(28*scale,9*scale,{.06f,.07f,.18f,.18f}).radius(20*scale).build();
        l.text("modal.title",26,16,w-94,44,title,21,ink,680);
        iconButton(l,"modal.dismiss",w-58,22,closePath,tr("取消"),[]{overlay.dismiss();});
        if(close) closePanel(l,w);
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
    const float room=std::max(above,screen.height-below)-margin;
    const int limit=m.models?6:9;
    const int rows=std::min(limit,std::max(3,int((room/s-12)/row)));
    m.visible=count<=rows?count:std::max(3,int(std::min(float(limit),(room/s-50)/row)));
    const bool paged=count>m.visible;
    m.first=std::clamp(m.first,std::max(0,m.current-m.visible+1),std::min(m.current,count-m.visible));
    const float height=12+row*m.visible+(paged?38:0);
    const float x=std::clamp(m.anchor.x,margin,std::max(margin,screen.width-margin-width*s));
    const float y=std::clamp(below+height*s<=screen.height-margin?below:above-height*s,
                             margin,screen.height-margin-height*s);
    ui.stack("dropdown").stackingContext().focusScope().zIndex(100).size(screen.width,screen.height)
        .onDismiss([]{overlay.dismiss();}).content([&]{
        ui.rect("dropdown.shade").size(screen.width,screen.height).color({0,0,0,.035f})
            .onClick([]{overlay.dismiss();}).tabStop(false).focusable(false).cursor(eui::CursorShape::Arrow).build();
        Layout l{ui,s,x,y};
        ui.rect("dropdown.list").position(x,y).size(width*s,height*s).color(paper).border(s,line)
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
        for(int j=0;j<m.visible;++j) {
            const int i=m.first+j;
            const bool selected=i==m.selected;
            const auto id="option."+std::to_string(i);
            const float top=6+j*row,w=width-(paged?18:12);
            auto b=ui.rect(id);
            b.position(x+6*s,y+top*s).size(w*s,(row-2)*s).radius(9*s)
                .states(selected?tint:paper,rgb(0xedeaff),rgb(0xe2ddff))
                .accessible(eui::AccessibleRole::ListItem,m.items[i]).accessibleSelected(selected)
                .onClick([i]{overlay.choose(i);}).focusable(false).tabStop(false).cursor(eui::CursorShape::Hand);
            if(m.current==i && !selected) b.border(s,rgb(0xbfb6fa));
            b.build();
            if(m.models) {
                const auto& model=m.models->models.at(i);
                l.box(id+".badge",16,top+11,53,32,selected?paper:subtle,8);
                l.text(id+".slot",16,top+11,53,32,"#"+std::to_string(model.slot),14,accent,600,1);
                l.text(id+".name",81,top+3,w-113,26,model.name.empty()?model.modelFile:model.name,16,selected?accent:ink,600);
                l.text(id+".format",81,top+28,w-113,21,modelFormat(model),13,muted);
            } else l.text(id+".name",18,top,w-45,row-2,m.items[i],15,selected?accent:ink,selected?620:450);
            if(selected) l.icon(id+".tick",w-23,top+row/2-11,20,tickPath,accent);
        }
        if(paged) {
            const float track=row*m.visible-8;
            const float thumb=std::max(18.f,track*m.visible/count);
            l.box("scroll",width-8,10+(track-thumb)*m.first/(count-m.visible),3,thumb,rgb(0xc3bce6),1.5f);
            l.box("page.line",10,height-42,width-20,1,line);
            l.text("range",10,height-40,width-20,36,std::to_string(m.first+1)+"–"+
                   std::to_string(m.first+m.visible)+" / "+std::to_string(count),13,muted,500,1);
            for(int i=0;i<2;++i) {
                const float left=i?width-42:10;
                const bool active=i?m.first+m.visible<count:m.first>0;
                const auto id=i?"next.page":"prev.page";
                ui.rect(id).position(x+left*s,y+(height-37)*s).size(32*s,32*s).radius(8*s)
                    .states(paper,tint,subtle).accessible(eui::AccessibleRole::Button,tr(i?"下一页":"上一页"))
                    .onClick([i]{
                        auto& menu=overlay.menu;
                        menu.move(i?menu.first+2*menu.visible-1:menu.first-menu.visible);
                        requestUpdate();
                    }).disabled(!active).tabStop(false).focusable(false).build();
                l.icon(std::string(id)+".icon",left+7,height-30,18,i?downPath:"M6 15l6-6 6 6",active?accent:line);
            }
        }
    }).build();
}

void drawOverlays(eui::Ui& ui,const eui::Screen& screen,float scale) {
    if(scale<=0) return;
    if(overlay.panel!=Panel::None) modal(ui,screen,scale);
    if(overlay.menu.open()) dropdown(ui,screen,scale);
}
