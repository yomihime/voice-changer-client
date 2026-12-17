// Included inside gui.cpp's UI namespace. Only the controller dispatches writes.
std::wstring wideText(const std::string& s) {
    if (s.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    std::wstring result(n,L'\0');
    if(n) MultiByteToWideChar(CP_UTF8,0,s.data(),int(s.size()),result.data(),n);
    return result;
}
void changeForm(const std::function<void(LibraryForm&)>& fn) {
    client.update([&](View& v){if(!v.running){fn(v.form);v.error.clear();v.result.clear();}});
}
void editDetails() {
    auto data=client.read().form;
    overlay.begin(Panel::Details);
    overlay.name=data.name;
    overlay.description=data.description;
}

fs::path selectPath(const std::string& title,const wchar_t* filter,const wchar_t* extension=nullptr,
                    bool save=false) {
    wchar_t value[32768]{};
    OPENFILENAMEW d{};
    auto caption=wideText(title);
    d.lStructSize=sizeof d;
    d.hwndOwner=GetActiveWindow();
    d.lpstrTitle=caption.c_str();
    d.lpstrFilter=filter;
    d.lpstrFile=value;
    d.nMaxFile=32768;
    d.lpstrDefExt=extension;
    d.Flags=OFN_EXPLORER|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST|(save?0:OFN_FILEMUSTEXIST);
    if(save?GetSaveFileNameW(&d):GetOpenFileNameW(&d)) return value;
    return {};
}

std::vector<int> vacant(const View& v) {
    std::vector<int> slots;
    if (!v.connection.catalog) return slots;
    std::array<bool,500> used{};
    for(int n:v.connection.catalog->occupied) if(n>=0 && n<500) used[n]=true;
    for(auto& m:v.connection.catalog->models) if(m.slot>=0 && m.slot<500) used[m.slot]=true;
    for(int i=0;i<500;++i) if(!used[i]) slots.push_back(i);
    return slots;
}

void chooseSlot() {
    const auto v=client.read();
    auto slots=vacant(v);
    if(slots.empty()) return;
    static constexpr int perPage=20;
    int selected=-1;
    auto it=std::find(slots.begin(),slots.end(),v.form.target);
    if(it!=slots.end()) selected=int(it-slots.begin());
    auto showPage=[slots,selected](int page) {
        const int begin=page*perPage;
        std::vector<std::string> items;
        for(int i=begin;i<int(slots.size()) && i<begin+perPage;++i)
            items.push_back("#"+std::to_string(slots[i]));
        const int current=selected>=begin && selected<begin+perPage?selected-begin:-1;
        menuChoice(std::move(items),current,[slots,begin](int i){
            changeForm([&](auto& f){f.target=slots.at(begin+i);});
        });
    };
    if(slots.size()<=perPage) return showPage(0);
    std::vector<std::string> ranges;
    for(int i=0;i<int(slots.size());i+=perPage) {
        const int end=std::min(i+perPage,int(slots.size()))-1;
        ranges.push_back("#"+std::to_string(slots[i])+" – #"+std::to_string(slots[end]));
    }
    menuChoice(std::move(ranges),selected<0?-1:selected/perPage,std::move(showPage));
}
void newImport() {
    const auto catalog=client.read().connection.catalog;
    if(!catalog) return;
    std::wstring pattern;
    for(const auto* format:{"pth","onnx","zip"}) if(catalog->canImport(format)) {
        if(!pattern.empty()) pattern+=L";";
        pattern+=L"*."+wideText(format);
    }
    if(pattern.empty()) return;
    auto filter=wideText(tr("模型"))+L" ("+pattern+L")"+L'\0'+pattern+L'\0';
    if(catalog->canImport("zip")) filter+=std::wstring(L"Beatrice V2 (*.zip)")+L'\0'+L"*.zip"+L'\0';
    auto path=selectPath(tr("选择可信来源的模型"),filter.c_str());
    if(path.empty()) return;
    auto slots=vacant(client.read());
    if(slots.empty()) return;
    changeForm([&](auto& f){
        f={};
        f.action=LibraryAction::Import;
        f.weights=path;
        f.name=path.stem().u8string();
        f.target=slots.front();
    });
}
void saveCopy(bool full) {
    auto v=client.read();
    if(!v.model()) return;
    bool onnx=v.model()->isONNX,zip=v.model()->beatrice()&&!onnx;
    auto path=full?selectPath(tr("输入要新建的导出文件夹名"),L"*\0*.*\0\0",nullptr,true):
        selectPath(tr("下载权重到新文件"),zip?L"Beatrice V2\0*.zip\0\0":onnx?L"ONNX\0*.onnx\0\0":L"PyTorch\0*.pth\0\0",
                   zip?L"zip":onnx?L"onnx":L"pth",true);
    if(path.empty()) return;
    changeForm([&](auto& f){
        f.action=full?LibraryAction::Export:LibraryAction::Download;
        f.destination=path;
    });
    client.run(Job::Library);
}
void cancelForm() {
    client.update([](View& v){resetForm(v);v.result.clear();v.error.clear();});
}
void manageModels(Layout& l,float w,const View& v) {
    const auto& f=v.form;
    const auto* m=v.model();
    const auto& h=v.connection;
    const bool idle=!v.running, ready=idle&&h.modelManagement&&!h.busy&&!h.passthrough;
    const bool adding=f.action==LibraryAction::Import;
    const bool removing=f.action==LibraryAction::Delete;
    const bool moving=f.action==LibraryAction::Move;
    const bool converting=f.action==LibraryAction::Convert;
    const bool editing=f.action==LibraryAction::Edit;
    const bool editable=ready&&(adding||(m&&(m->metadataEditable||moving||removing||converting)));
    const bool onnx=h.catalog&&h.catalog->canImport("onnx");
    const bool canImport=onnx||(h.catalog&&(h.catalog->canImport("pth")||h.catalog->canImport("zip")));
    const bool zip=adding&&_wcsicmp(f.weights.extension().c_str(),L".zip")==0;
    std::vector<std::string> precisions;
    if(onnx&&m) for(auto p:{"fp32","fp16","int8"}) if(m->canConvert(p,h.backendFor(*m))) precisions.emplace_back(p);
    const bool modified=m&&(f.name!=m->name||f.description!=m->description||!f.icon.empty()||f.removeIcon);
    const bool movable=ready&&m&&v.selected!=h.slot;
    auto slots=vacant(v);
    const float side=std::clamp(.39f*w,302.f,390.f),x=side+18,rw=w-x;
    l.box("shelf",0,0,side,420,palette.paper,17,true);
    l.text("shelf.title",20,11,side-156,42,tr("模型管理"),20,palette.ink,650);
    l.text("shelf.count",side-134,14,114,36,std::to_string(h.catalog?h.catalog->occupied.size():0)+" / 500",15,palette.muted,500,2);
    auto name=m?"#"+std::to_string(m->slot)+"   "+(m->name.empty()?m->modelFile:m->name):tr("暂无可选模型");
    l.button("list",20,68,side-40,43,"",[]{selectSetting(0);},idle&&editing&&h.catalog&&!h.catalog->occupied.empty(),Style::Outline,name);
    l.text("list.slot",32,68,side-80,43,name,16,palette.ink,550);
    l.icon("list.arrow",side-50,80,18,"M6 9l6 6 6-6",palette.muted);
    l.tile("thumb",20,132,70,palette.tint,12);
    if(auto art=libraryArt.bind(v.artwork(v.selected))) l.ui.image("thumbnail").stream(art).position(l.left+20*l.s,l.row(132,70))
        .size(70*l.s,70*l.s).cover().radius(12*l.s).build();
    else l.icon("thumb.placeholder",35,147,40,"M3 10v4 M8 6v12 M12 3v18 M16 6v12 M21 10v4",palette.accent);
    l.text("shelf.format",104,128,side-124,26,m?modelFormat(*m):"—",15,palette.ink,550);
    l.text("shelf.weights",104,154,side-124,26,m?m->modelFile:"—",14,palette.muted);
    l.text("shelf.index",104,180,side-124,26,m&&m->beatrice()?m->descriptor.version:
           m&&!m->indexFile.empty()?m->indexFile:tr("无索引"),14,palette.muted);
    l.box("shelf.rule",20,222,side-40,1,palette.line);
    const float col=(side-50)/2;
    bool active=ready&&m&&!m->descriptor.playbackOnly&&!modified&&editing;
    l.button("download",20,243,col,39,tr("下载权重"),[]{saveCopy(false);},active);
    l.button("export",30+col,243,col,39,tr("完整导出"),[]{saveCopy(true);},active);
    l.button("move",20,292,col,39,tr("移动槽位"),[target=slots.empty()?-1:slots.front()]{
        changeForm([&](auto& form){form.action=LibraryAction::Move;form.target=target;});
    },active&&movable&&!slots.empty());
    l.button("delete",30+col,292,col,39,tr("删除模型"),[]{
        changeForm([](auto& form){form.action=LibraryAction::Delete;});
    },active&&movable);
    if(!precisions.empty()) {
        const bool enabled=active&&!slots.empty();
        l.button("convert",20,355,col,44,tr("转为 ONNX"),[target=slots.empty()?-1:slots.front(),p=precisions.front()]{
            changeForm([&](auto& form){form.action=LibraryAction::Convert;form.target=target;form.precision=p;});
        },enabled,enabled?Style::Soft:Style::Outline);
    }
    const bool importEnabled=ready&&canImport&&!modified&&editing&&!slots.empty();
    l.button("import",precisions.empty()?20:30+col,355,precisions.empty()?side-40:col,44,tr("＋  导入模型"),newImport,
             importEnabled,importEnabled?Style::Soft:Style::Outline);
    l.box("details",x,0,rw,420,palette.paper,17,true);
    l.text("details.title",x+20,12,rw-156,40,converting?tr("转为 ONNX"):adding?tr("导入模型"):moving?tr("移动槽位"):removing?tr("删除模型"):tr("模型资料"),
           20,removing?palette.red:palette.ink,650);
    l.button("cancel.form",w-126,14,106,35,editing?tr("撤销修改"):tr("取消"),cancelForm,idle,Style::Soft);
    auto row=[&](int i,const std::string& label,const std::string& value,Action fn,bool on=true) {
        const float y=63+53.f*i;
        const auto id="row."+std::to_string(i);
        l.text(id+".caption",x+20,y,105,40,label,15,palette.muted,500);
        l.button(id,x+128,y,rw-148,40,"",fn,editable&&on,Style::Outline,label+" "+value);
        l.text(id+".value",x+140,y,rw-190,40,value,15,on?palette.ink:palette.muted);
        if(on) l.icon(id+".edit",w-49,y+11,17,"M9 18l6-6-6-6",palette.accent);
    };
    if(converting) {
        row(0,tr("当前模型"),name,[]{},false);
        row(1,tr("目标空槽"),"#"+std::to_string(f.target),chooseSlot);
        row(2,tr("精度"),f.precision=="int8"?tr("静态 INT8"):precisionLabel(f.precision),[precisions,p=f.precision]{
            std::vector<std::string> labels;
            int current=-1;
            for(auto& value:precisions) {
                if(value==p) current=int(labels.size());
                labels.push_back(value=="int8"?tr("静态 INT8"):precisionLabel(value));
            }
            menuChoice(std::move(labels),current,[precisions](int i){
                changeForm([&](auto& form){
                    form.precision=precisions.at(i);
                    if(form.precision!="int8") form.calibration.clear();
                });
            });
        },precisions.size()>1);
        if(f.precision=="int8") {
            row(3,tr("校准音频"),f.calibration.empty()?tr("选择校准 WAV"):f.calibration.filename().u8string(),[]{
                auto wav=selectPath(tr("选择校准 WAV"),L"WAV\0*.wav\0\0");
                if(!wav.empty()) changeForm([&](auto& form){form.calibration=wav;});
            });
            l.text("convert.wav",x+20,268,rw-40,26,tr("16 位 PCM，单声道或立体声，16–96 kHz"),14,palette.muted);
            l.text("convert.length",x+20,294,rw-40,26,tr("语音 3–30 秒，最大 16 MiB"),14,palette.muted);
            l.text("convert.copy",x+20,320,rw-40,26,tr("保留原模型，新模型使用 Legacy。"),14,palette.muted);
        } else {
            l.text("convert.copy",x+20,233,rw-40,32,tr("原模型保留，索引和封面一并复制。"),14,palette.muted);
            l.text("convert.backend",x+20,270,rw-40,32,tr("新模型使用 Legacy 后端。"),14,palette.muted);
        }
    } else if(moving||removing) {
        row(0,tr("当前模型"),name,[]{},false);
        if(moving) row(1,tr("目标空槽"),"#"+std::to_string(f.target),chooseSlot);
        l.text("confirm.info",x+20,187,rw-40,40,removing?tr("模型会移入服务端回收目录，可手动恢复。"):tr("只移动到空槽，保留模型文件和资料。"),15,removing?palette.red:palette.muted);
        l.text("confirm.file",x+20,238,rw-40,35,m?m->modelFile:"",15,palette.ink,550);
        l.text("confirm.shared",x+20,290,rw-40,35,tr("此操作也会影响使用该模型的其他引擎。"),14,palette.muted);
    } else {
        row(0,tr("名称"),f.name.empty()?tr("填写名称"):f.name,editDetails);
        row(1,tr("描述"),f.description.empty()?tr("添加描述"):f.description,editDetails);
        row(2,tr("封面"),!f.icon.empty()?f.icon.filename().u8string():
            f.removeIcon||!m||adding||m->iconFile.empty()?tr("选择图片"):m->iconFile,[]{
            menuChoice({tr("选择图片"),tr("移除封面")},-1,[](int i){
                if(i==1) changeForm([](auto& form){form.icon.clear();form.removeIcon=true;});
                else {
                    auto p=selectPath(tr("选择图片"),L"PNG, JPEG, BMP\0*.png;*.jpg;*.jpeg;*.bmp\0\0");
                    if(!p.empty()) changeForm([&](auto& form){form.icon=p;form.removeIcon=false;});
                }
            });
        },h.catalog&&h.catalog->coverUpload);
        if(adding) {
            if(zip) row(3,tr("模型"),"Beatrice V2 · ZIP",[]{},false);
            else row(3,tr("索引文件"),f.index.empty()?tr("可选 .index"):f.index.filename().u8string(),[]{
                auto pick=[](int i){
                    if(i==1) changeForm([](auto& form){form.index.clear();});
                    else {
                        auto p=selectPath(tr("选择索引"),L"Index\0*.index\0\0");
                        if(!p.empty()) changeForm([&](auto& form){form.index=p;});
                    }
                };
                if(client.read().form.index.empty()) pick(0);
                else menuChoice({tr("更换文件"),tr("移除索引")},-1,pick);
            });
            row(4,tr("目标空槽"),"#"+std::to_string(f.target),chooseSlot);
            l.text("weight",x+20,324,rw-40,28,f.weights.filename().u8string(),14,palette.muted);
        } else {
            l.text("specs",x+20,237,rw-40,31,h.backend=="hybrid"?
                   !onnx&&h.catalog&&h.catalog->canImport("pth")?"RVC v2 · 32 / 40 / 48 kHz · PTH":
                   h.catalog&&h.catalog->canImport("zip")?
                   (h.catalog->canImport("pth")?"RVC v2 · PTH / ONNX    |    Beatrice rc.0 · ZIP / ONNX":"RVC v2 · ONNX    |    Beatrice rc.0 · ZIP / ONNX"):
                   h.hybridRvcV2?(h.catalog&&h.catalog->canImport("pth")?"RVC v2 · 32 / 40 / 48 kHz · PTH / ONNX":"RVC v2 · 32 / 40 / 48 kHz · ONNX"):
                   (h.catalog&&h.catalog->canImport("pth")?"RVC v2 · F0 · 48 kHz · PTH / ONNX":"Hybrid · RVC v2 · F0 · 48 kHz · ONNX"):
                   tr("封面支持 PNG、JPEG、BMP，最大 4 MB"),14,palette.muted);
            l.text("notes",x+20,279,rw-40,31,m&&m->beatrice()&&!m->isONNX?tr("完整导出包含 ZIP、封面及参数。"):tr("完整导出包含权重、索引、封面及参数。"),14,palette.muted);
        }
    }
    l.button("commit",x+20,357,rw-40,43,converting?tr("确认转换"):adding?tr("确认导入"):moving?tr("确认移动"):removing?tr("确认删除"):tr("保存资料"),
        []{client.run(Job::Library);},editable&&(converting?onnx&&m&&m->canConvert(f.precision,h.backendFor(*m))
            &&(f.precision!="int8"||!f.calibration.empty()):
            moving||removing||(!f.name.empty()&&(adding||modified))),
        removing?Style::Danger:Style::Primary);
}
