// Startup preferences stay local. A live handover affects only the running stream.
std::string routeReason(vc::Inference::Block reason) {
    using B=vc::Inference::Block;
    switch(reason) {
    case B::Unknown: return tr("服务端不支持选择");
    case B::Policy: return tr("服务端未授权");
    case B::Cuda: return tr("CUDA 不可用");
    case B::Missing: return tr("方案不可用");
    case B::Shared: return tr("不支持共享");
    case B::Runtime: return tr("运行时与当前模型、设备或会话不兼容");
    default: return {};
    }
}

using Route=vc::HybridRoute;
using Block=vc::Inference::Block;
constexpr std::array<const char*,5> cudaPresets{"cuda-all","cuda-all-e","cuda-all-d","cuda-all-f","cuda-all-g"};
constexpr std::array<const char*,3> cpuPresets{"cpu","cpu-compact","ort"};
constexpr std::string_view tierCodes="aedfg";

std::string liveTierId(const std::string& id) {
    if (const auto tier=vc::profileTier(id)) return cudaPresets[tierCodes.find(tier)];
    if (auto route=vc::hybridRoute(id); route && vc::cudaIndex(route->front())>=0 &&
        std::all_of(route->begin(),route->end(),[&](const auto& t){
            return vc::cudaIndex(t)==vc::cudaIndex(route->front());})) {
        for (auto& token:*route) token=std::string("g0")+token.back();
        return vc::profileId(*route);
    }
    return id;
}

std::string tierLabel(const std::string& id) {
    if (id=="cuda-all") return tr("超级质量");
    if (id=="cuda-all-e") return tr("质量");
    if (id=="cuda-all-d") return tr("均衡");
    if (id=="cuda-all-f") return tr("性能");
    if (id=="cuda-all-g") return tr("超级性能");
    if (id=="cpu") return "OpenVINO";
    if (id=="cpu-compact") return tr("紧凑");
    if (id=="ort") return "ONNX Runtime";
    return tr("自定义");
}

std::string tierCaution(std::string_view id) {
    if (id=="cuda-all") return tr("负载可能较高");
    if (id=="cuda-all-g") return tr("音质可能下降");
    return {};
}

std::string gpuLabel(int card) {return "CUDA "+std::to_string(card);}
std::string ovLabel(int card) {return "OpenVINO GPU."+std::to_string(card);}
std::string ovCardLabel(const vc::Inference& plan,int card) {
    const auto it=plan.openvinoDevices.find(card);
    return ovLabel(card)+(it==plan.openvinoDevices.end() || it->second.empty()?"":"   ·   "+it->second);
}

const std::array<Route,4> npuRoutes{{{"n","c","c"},{"c","n","c"},{"c","c","n"},{"n","n","n"}}};
const std::array<Route,4> rocmRoutes{{{"r","o","o"},{"o","r","o"},{"o","o","r"},{"r","r","r"}}};
bool hasRocm(const Route& route) {return std::find(route.begin(),route.end(),"r")!=route.end();}
bool hasNpu(const Route& route) {return std::find(route.begin(),route.end(),"n")!=route.end();}
constexpr std::array<const char*,4> ovPresets{"ov-f32","ov-cpu-f32","ov-balanced","ov-f16"};
Route ovRoute(int card,const std::string& id) {
    const std::string token="v"+std::to_string(card)+(id=="ov-f32" || id=="ov-cpu-f32"?"a":"h");
    return {token,id=="ov-balanced" || id=="ov-cpu-f32"?"c":token,token};
}
int firstOv(const Route& route) {
    for (const auto& token:route) if (vc::ovIndex(token)>=0) return vc::ovIndex(token);
    return -1;
}
std::string ovTier(const std::string& id) {
    if (id=="ov-f32") return "FP32";
    if (id=="ov-cpu-f32") return "FP32 + CPU";
    if (id=="ov-balanced") return "FP16 + CPU";
    return "FP16";
}
std::string cardLabel(const vc::Inference& plan,int card) {
    const auto it=plan.cudaDevices.find(card);
    return gpuLabel(card)+(it==plan.cudaDevices.end() || it->second.empty()?"":"   ·   "+it->second);
}

int singleGPU(const Route& route) {
    const int id=vc::cudaIndex(route[0]);
    return vc::cudaIndex(route[1])==id && vc::cudaIndex(route[2])==id?id:-1;
}
Route onCard(Route route,int card) {
    for (auto& token:route) if (vc::cudaIndex(token)>=0)
        token="g"+std::to_string(card)+token.back();
    return route;
}

std::string routeSummary(const Route& route) {
    std::string text;
    for (const auto& token:route) {
        if (!text.empty()) text+="  /  ";
        const int id=vc::cudaIndex(token);
        text+=id>=0?gpuLabel(id):vc::ovIndex(token)>=0?"OV."+std::to_string(vc::ovIndex(token)):token=="r"?"ROCm":token=="n"?"NPU":token=="o"?"ORT":"CPU";
    }
    return text;
}
std::string presetLabel(const std::string& id) {
    const auto route=vc::hybridRoute(id);
    if (!route) return "—";
    if (auto tier=vc::profileTier(id)) {
        const auto label=tierLabel(cudaPresets[tierCodes.find(tier)]);
        const int card=firstOv(*route);
        const auto device=hasRocm(*route)?"ROCm":hasNpu(*route)?"NPU":card>=0?ovLabel(card):
            vc::profileId(*route)=="cpu"?"OpenVINO CPU":vc::profileId(*route)=="ort"?"ONNX Runtime CPU":routeSummary(*route);
        return device+" · "+label;
    }
    if (hasRocm(*route)) return tr("ROCm · 实验性")+" · "+routeSummary(*route);
    if (hasNpu(*route)) return tr("NPU · 实验性")+" · "+routeSummary(*route);
    const int ov=firstOv(*route);
    if (ov>=0) {
        for (auto id:ovPresets) if (ovRoute(ov,id)==*route) return ovLabel(ov)+" · "+ovTier(id);
        return tr("自定义")+" · "+routeSummary(*route);
    }
    const int card=singleGPU(*route);
    if (card>=0) return gpuLabel(card)+" · "+tierLabel(vc::profileId(onCard(*route,0)));
    if (std::any_of(route->begin(),route->end(),[](const auto& t){return vc::cudaIndex(t)>=0;}))
        return tr("自定义")+" · "+routeSummary(*route);
    return "CPU · "+tierLabel(vc::profileId(*route));
}

std::string stagePrecision(const std::string& token) {
    if (token=="n" || token=="r") return tr("自动");
    if (vc::ovIndex(token)>=0) return token.back()=='h'?"FP16":"FP32";
    switch(token.back()) {
    case 'e': return "FP16";
    case 'd': return tr("FP16 · 相位保护");
    case 'f': return tr("FP16 · 中间层");
    case 'g': return tr("FP16 · 扩展");
    default: return tr("原始精度");
    }
}

void chooseRoute(Route route, char tier=0) {
    // An explicit quality change can adjust precision on the selected OV cards.
    // Stage edits and device choices made afterward remain authoritative.
    if (tier) {
        const auto& plan=client.read().connection.inference;
        for (int i=0;i<3;++i) if (vc::ovIndex(route[i])>=0) {
            auto candidate=route[i];
            const bool half=i==0?tier!='a':i==1?(tier=='f'||tier=='g'):(tier!='a'&&tier!='e');
            candidate.back()=half?'h':'a';
            const auto& choices=plan.stageOptions[i];
            if (std::find(choices.begin(),choices.end(),candidate)!=choices.end()) route[i]=candidate;
        }
    }
    if (singleGPU(route)<0 && !tier) {
        const auto& tiers=client.read().connection.inference.qualityTiers;
        tier=vc::profileTier(overlay.profile);
        auto cpuOnly=[](const Route& stages) {
            return std::all_of(stages.begin(),stages.end(),[](const auto& t){return t=="c" || t=="o";});
        };
        const bool cpu=cpuOnly(route);
        if (cpu!=cpuOnly(overlay.stages)) tier=0;
        if (cpu && !tier && std::find(tiers.begin(),tiers.end(),"g")!=tiers.end()) tier='g';
        if (!tier && std::find(tiers.begin(),tiers.end(),"e")!=tiers.end()) tier='e';
        if (std::find(tiers.begin(),tiers.end(),std::string(1,tier))==tiers.end()) tier=0;
    }
    overlay.stages=route;
    overlay.profile=vc::profileId(route,tier);
    if (singleGPU(route)>=0) overlay.preferredCard=singleGPU(route);
}

using Choices=std::vector<std::string>;
void addChoice(Choices& choices,const std::string& value) {
    if (std::find(choices.begin(),choices.end(),value)==choices.end()) choices.push_back(value);
}

// Older servers enumerate complete profiles only. Expose the devices they
// actually offer, but still validate the combination before saving it.
std::array<Choices,3> optionsFor(const vc::Inference& plan,bool shared) {
    auto options=plan.stageOptions;
    if (shared && plan.sharedProfiles.empty()) return {};
    if (shared) for (auto& stage:options)
        stage.erase(std::remove_if(stage.begin(),stage.end(),[](const auto& t){return t=="n" || t=="r";}),stage.end());
    for (const auto& id:plan.profiles) if (plan.blocked(id,shared)==Block::None) {
        const auto route=vc::hybridRoute(id);
        if (route) for (int i=0;i<3;++i) addChoice(options[i],(*route)[i]);
    }
    return options;
}

void inferencePicker(Layout& l,const std::string& key,float x,float y,float width,
        const std::string& label,const std::string& current,Choices items,int index,std::function<void(int)> apply) {
    const bool enabled=items.size()>1 || (!items.empty() && index<0);
    l.button(key,x,y,width,39,"",[items,index,apply]{menuChoice(items,index,apply);},
        enabled,Style::Outline,label+"  "+current);
    l.text(key+".value",x+12,y,width-(enabled?44:22),39,current,14,enabled?palette.ink:palette.muted,550);
    if (enabled) l.icon(key+".arrow",x+width-27,y+11,17,"M6 9l6 6 6-6",palette.muted);
}

void stageControls(Layout& l,float w,const vc::Inference& plan,const std::array<Choices,3>& options,float shift) {
    l.text("stage.device",164,331+shift,262,28,tr("推理设备"),13,palette.muted,550);
    l.text("stage.precision",448,331+shift,w-474,28,tr("精度"),13,palette.muted,550);
    for (int i=0;i<3;++i) {
        const auto key="stage."+std::to_string(i);
        const auto title=tr(i==0?"内容特征":i==1?"音高检测":"解码器");
        const float y=363+shift+i*48.f;
        l.text(key+".title",26,y,130,39,title,14,palette.ink,600);
        const auto token=overlay.stages[i];
        const auto device=[](const std::string& t){return t.size()>1?t.substr(0,t.size()-1):t;};
        const auto name=[&](const std::string& t)->std::string {
            if (t=="r") return tr("ROCm · 实验性");
            if (t=="n") return tr("NPU · 实验性");
            if (t=="c") return "CPU · OpenVINO";
            if (t=="o") return "CPU · ONNX Runtime";
            if (vc::ovIndex(t)>=0) return ovCardLabel(plan,vc::ovIndex(t));
            return cardLabel(plan,vc::cudaIndex(t));
        };
        Choices devices,labels,precisions,levels;
        int selected=-1,level=-1;
        for (const auto& t:options[i]) {
            const auto id=device(t);
            if (std::find(devices.begin(),devices.end(),id)==devices.end()) {
                if (id==device(token)) selected=int(devices.size());
                devices.push_back(id);
                labels.push_back(name(t));
            }
            if (id==device(token)) {
                if (t==token) level=int(levels.size());
                levels.push_back(t);
                precisions.push_back(stagePrecision(t));
            }
        }
        inferencePicker(l,key+".device",164,y,270,title,name(token),labels,selected,
            [i,devices,choices=options[i]](int j) {
                auto route=overlay.stages;
                auto next=devices.at(j);
                if (next[0]=='g' || next[0]=='v') {
                    const auto keep=next+route[i].back();
                    const auto first=std::find_if(choices.begin(),choices.end(),[&](const auto& t){
                        return t.substr(0,t.size()-1)==next;
                    });
                    if (first==choices.end()) return;
                    next=std::find(choices.begin(),choices.end(),keep)!=choices.end()?keep:*first;
                }
                route[i]=next;
                chooseRoute(route);
            });
        inferencePicker(l,key+".precision",448,y,w-474,title+" "+tr("精度"),
            stagePrecision(token),precisions,level,[i,levels](int j) {
                auto route=overlay.stages;
                route[i]=levels.at(j);
                chooseRoute(route);
            });
    }
}

std::string runtimeLabel(const std::string& id) {
    if (id=="rtx") return "TensorRT-RTX";
    if (id=="torch") return "PyTorch CUDA";
    if (id=="ort") return "ONNX Runtime";
    if (id=="ov") return "OpenVINO";
    if (id=="mixed") return tr("混合运行时");
    return id=="auto"?tr("自动"):"—";
}

std::string activeProfile(const vc::Inference& plan) {
    const auto label=presetLabel(plan.profile);
    const std::string runtime=plan.tensorRtx?"TensorRT-RTX":plan.runtimeControls?runtimeLabel(plan.runtime):"";
    return runtime.empty() || label.rfind(runtime,0)==0?label:runtime+" · "+label;
}

void inferenceButton(Layout& l,float x,float y,float w,const View& v) {
    const auto& saved=v.connection.inference.beatrice?client.desktop.beatriceProfile:client.desktop.hybridProfile;
    const auto& plan=v.connection.inference;
    const auto name=plan.beatrice?beatriceDevice(plan,v.running?plan.profile:saved.empty()?plan.defaultProfile:saved):
        v.running?activeProfile(plan):saved.empty()?tr("跟随服务端"):presetLabel(saved);
    const auto& pin=client.desktop.hybridRuntime;
    const auto display=!v.running && plan.runtimeControls && !plan.beatrice && (pin=="rtx" || pin=="torch")
        ?runtimeLabel(pin)+" · "+name:name;
    const bool enabled=!v.running || v.canChangeProfile();
    l.button("inference.open",x,y,w,35,"",[]{overlay.begin(Panel::Inference);},enabled,
        enabled?Style::Soft:Style::Outline,tr("推理设置")+" · "+display);
    l.text("inference.open.name",x+12,y,w-38,35,tr("推理设置")+"   ·   "+display,14,
        enabled?palette.accent:palette.muted,600);
    if (enabled) l.icon("inference.arrow",x+w-25,y+10,15,"M9 5l7 7-7 7",palette.accent);
}

float inferenceHeight() {
    const float base=overlay.liveProfile?(overlay.liveWindow?382.f:292.f):
        (overlay.advanced?620.f:440.f)+(overlay.runtime.empty()?0.f:46.f);
    return base+(overlay.weights.empty()?0.f:84.f);
}

std::string weightLabel(const std::string& id) {
    if (id=="full") return tr("完整版");
    if (id=="core32") return tr("32 帧核心");
    if (id=="v384" || id=="w256") return tr("精简版")+(id=="v384"?" 384":" 256");
    return tr("未安装");
}

std::string activeWeights(const vc::Inference& plan) {
    const auto& pair=plan.effectiveWeights;
    const auto split=pair.find('.');
    if (split==std::string::npos) return {};
    const bool override=pair.substr(0,split)=="override";
    const auto pitch=pair.substr(split+1);
    if (!vc::validWeights(override?"full."+pitch:pair)) return {};
    const auto vec=override?tr("嵌入器覆盖"):"ContentVec "+weightLabel(pair.substr(0,split));
    return tr("当前权重")+"   "+vec+"   /   RMVPE "+weightLabel(pitch);
}

void weightControls(Layout& l,float w,float y,const vc::Inference& plan,const vc::ModelSlot* model) {
    const auto split=overlay.weights.find('.');
    const auto width=(w-64)/2;
    for (bool content:{true,false}) {
        const auto& ids=content?plan.contentWeights:plan.pitchWeights;
        const auto id=content?overlay.weights.substr(0,split):overlay.weights.substr(split+1);
        const auto it=std::find(ids.begin(),ids.end(),id);
        const int index=it==ids.end()?-1:int(it-ids.begin());
        const std::string title=content?"ContentVec":"RMVPE";
        Choices labels;
        for (const auto& name:ids) labels.push_back(title+"  ·  "+weightLabel(name));
        inferencePicker(l,content?"weights.vec":"weights.f0",content?26:38+width,y,width,title,
            index<0?title+"  ·  "+tr("未安装"):labels.at(index),labels,index,[ids,content](int i) {
                const auto point=overlay.weights.find('.');
                if (content) overlay.weights=ids.at(i)+overlay.weights.substr(point);
                else overlay.weights=overlay.weights.substr(0,point+1)+ids.at(i);
            });
    }
    const auto hint=!plan.offersWeights(overlay.weights)?tr("所选权重不可用，请在推理设置中重新选择"):
        model && !model->overrideEmbedder.empty()?tr("嵌入器覆盖优先"):
        overlay.weights.substr(split+1)=="core32"?tr("32 帧以外的窗口使用完整版 RMVPE"):
        plan.contentWeights.size()+plan.pitchWeights.size()==2 && plan.defaultWeights=="full.full"?
        tr("可在 Server 的「管理权重」中添加精简版"):tr("切换档位会保留权重选择");
    l.text("weights.hint",26,y+40,w-52,32,hint,13,plan.offersWeights(overlay.weights)?palette.muted:palette.red,500,2);
}

void presetButton(Layout& l,const std::string& key,float x,float y,float cell,const std::string& caption,
                  const std::string& note,bool chosen,bool enabled,Action choose) {
    l.button(key,x,y,cell,59,"",choose,enabled,
        chosen&&enabled?Style::Soft:Style::Outline,caption+" "+note,chosen&&enabled);
    const auto color=!enabled?palette.muted:chosen?palette.accent:palette.ink;
    l.text(key+".name",x+3,y+1,cell-6,note.empty()?56:32,caption,14,color,650,1);
    if (!note.empty()) l.text(key+".status",x+4,y+29,cell-8,25,note,12,enabled?palette.accent:palette.muted,500,1);
    if (chosen && enabled) l.box(key+".selected",x+14,y+56,cell-28,3,palette.accent,1.5f);
}

void inferencePanel(Layout& l,float w) {
    const auto v=client.read();
    const auto& plan=v.connection.inference;
    const bool shared=client.options.shared;
    const auto& selected=overlay.profile;
    if (overlay.liveProfile) {
        const bool valid=v.canChangeProfile();
        l.text("inference.current",200,18,w-277,40,tr("已确认")+"   "+activeProfile(plan),14,palette.green,600,2);
        l.text("inference.tiers",26,75,188,32,tr("质量预设"),16,palette.ink,650);
        const auto actual=activeWeights(plan);
        const auto hint=overlay.liveWindow?tr("保持当前模型和设备"):tr("保持当前模型、设备和分块");
        l.text("inference.status",212,75,w-238,32,actual.empty()?hint:actual,13,palette.muted,500,2);
        const float cell=(w-84)/5;
        for (int i=0;i<5;++i) {
            const std::string key=cudaPresets[i];
            const bool current=liveTierId(plan.profile)==key;
            const auto option=std::find_if(plan.liveProfiles.begin(),plan.liveProfiles.end(),
                [&](const auto& id){return liveTierId(id)==key;});
            const std::string id=current?plan.profile:option==plan.liveProfiles.end()?"":*option;
            const bool enabled=valid && (current || v.connection.canSwitchProfile(id));
            const auto note=current?tr("已确认"):!enabled?tr("方案不可用"):tierCaution(key);
            presetButton(l,"preset."+key,26+(cell+8)*i,115,cell,tierLabel(key),note,!id.empty()&&selected==id,enabled,
                         [id]{overlay.profile=id;});
        }
        const bool window=overlay.liveWindow && v.connection.canSwitchWindow(*overlay.liveWindow);
        if (overlay.liveWindow) {
            const float width=(w-76)/3;
            const auto picker=[&](int col,const std::string& key,const std::string& label,
                                   std::vector<int> options,int vc::Tuning::* field) {
                const float x=26+(width+12)*col;
                const int current=(*overlay.liveWindow).*field;
                Choices labels;
                int index=-1;
                for (auto& value:options) {
                    if (col) value*=48;
                    if (current==value) index=int(labels.size());
                    labels.emplace_back(col?durationLabel(value):blockLabel(value));
                }
                l.text(key+".caption",x,188,width,28,label,14,palette.muted,550);
                inferencePicker(l,key,x,222,width,label,index<0?"—":labels[index],labels,index,
                    [options,field](int i){
                        if (overlay.liveWindow) (*overlay.liveWindow).*field=options.at(i);
                    });
            };
            picker(0,"live.chunk",tr("音频分块"),blockChoices(v),&vc::Tuning::chunk);
            picker(1,"live.extra",tr("额外推理"),contextChoices(v,true),&vc::Tuning::extraFrames);
            picker(2,"live.fade",tr("交叉淡化"),contextChoices(v,false),&vc::Tuning::crossfadeFrames);
        }
        float shift=overlay.liveWindow?90.f:0.f;
        const bool weights=!overlay.weights.empty() && overlay.weights!=plan.weights;
        if (!overlay.weights.empty()) {
            weightControls(l,w,197+shift,plan,v.model());
            shift+=84.f;
        }
        l.box("inference.rule",26,197+shift,w-52,1,palette.line);
        l.text("inference.selected",26,204+shift,w-199,32,tr("所选方案")+"   "+tierLabel(liveTierId(selected)),15,palette.accent,600);
        l.text("inference.scope",26,238+shift,w-199,32,tr("准备期间继续变声，请保持连接"),13,palette.muted);
        l.button("inference.save",w-164,215+shift,138,45,window || weights?tr("平滑切换"):tr("切换档位"),[window,weights]{
            vc::LiveCommand command;
            command.profile=overlay.profile;
            if (window) command.tuning=overlay.liveWindow;
            if (weights) command.weights=overlay.weights;
            client.submit(std::move(command));
            overlay.dismiss();
        },valid && (!weights || plan.offersWeights(overlay.weights)) &&
          (((window || weights) && selected==plan.profile) || v.connection.canSwitchProfile(selected)),Style::Primary);
        return;
    }
    if (plan.beatrice) {
        const auto& id=selected.empty()?plan.defaultProfile:selected;
        const bool valid=plan.blocked(id,shared)==Block::None;
        l.text("inference.current",200,18,w-277,40,tr("已确认")+"   "+beatriceDevice(plan,plan.profile),14,palette.green,600,2);
        l.text("bea.title",26,78,w-52,34,"Beatrice V2   ·   FP32",19,palette.ink,650);
        l.text("bea.label",26,133,150,39,tr("推理设备"),15,palette.muted);
        Choices ids{""},names{tr("服务端默认")+"  ·  "+beatriceDevice(plan,plan.defaultProfile)};
        for (const auto& option:plan.profiles) if (plan.blocked(option,false)==Block::None) {
            ids.push_back(option);
            const auto route=*vc::hybridRoute(option);
            const int ov=firstOv(route), cuda=singleGPU(route);
            names.push_back(ov>=0?ovCardLabel(plan,ov):cuda>=0?cardLabel(plan,cuda):beatriceDevice(plan,option));
        }
        const auto it=std::find(ids.begin(),ids.end(),selected);
        inferencePicker(l,"bea.device",178,133,w-204,tr("推理设备"),it==ids.end()?"—":names[it-ids.begin()],
            names,it==ids.end()?-1:int(it-ids.begin()),[ids](int i){overlay.profile=ids.at(i);});
        const auto route=vc::hybridRoute(id);
        l.text("bea.note",26,202,w-52,52,route && firstOv(*route)>=0?
            tr("首次使用 GPU 需编译模型，可能需要几十秒。发声相位由 CPU 计算。"):id=="cpu"?
            tr("OpenVINO 负责推理，CPU 使用双精度计算发声相位。"):
            tr("仅列出服务端已安装且允许使用的推理方式。"),15,palette.muted);
        l.text("bea.scope",26,258,w-52,44,tr("Beatrice 使用独占会话，设备选择与 RVC 分开保存。"),
            14,shared?palette.red:palette.muted);
        l.box("inference.rule",26,342,w-52,1,palette.line);
        l.text("bea.selected",26,354,w-199,30,tr("所选方案")+"   "+beatriceDevice(plan,id),15,valid?palette.accent:palette.red,600);
        l.text("bea.save",26,383,w-199,34,client.prefs && client.prefs->status()==vc::Preferences::Status::ReadOnly?
            tr("仅此窗口生效，下次开始转换时使用"):tr("保存在本机，下次开始变声或文件转换时生效"),13,palette.muted);
        l.button("inference.save",w-164,364,138,45,tr("确认选择"),[]{
            const auto now=client.read();
            const auto& p=now.connection.inference;
            if (now.running || !p.beatrice || p.blocked(overlay.profile.empty()?p.defaultProfile:overlay.profile,client.options.shared)!=Block::None) return;
            client.desktop.beatriceProfile=overlay.profile;
            client.captureSettings();
            overlay.dismiss();
        },!v.running && valid,Style::Primary);
        return;
    }
    const auto& stages=overlay.stages;
    const auto base=plan.followProfile();
    const auto blocked=plan.selection(selected,shared,overlay.runtime,v.model());
    const bool follow=selected.empty();
    const int gpu=singleGPU(stages);
    const int ov=firstOv(stages);
    const bool npu=hasNpu(stages);
    const bool rocm=hasRocm(stages);
    const bool experimental=npu || rocm;
    const auto& experimentalRoutes=rocm?rocmRoutes:npuRoutes;
    const bool cpu=!experimental && ov<0 && std::none_of(stages.begin(),stages.end(),[](const auto& t){return vc::cudaIndex(t)>=0;});
    const auto preset=vc::profileId(onCard(stages,0));
    auto available=[&](const std::string& id){return plan.selection(id,shared,{},v.model());};
    auto allowed=[&](const Route& route){return available(vc::profileId(route))==Block::None;};
    auto preferredOv=[&](int card) {
        for (auto id:{"ov-balanced","ov-cpu-f32","ov-f16","ov-f32"}) {
            auto route=ovRoute(card,id);
            if (allowed(route)) return route;
        }
        return Route{};
    };
    std::vector<int> ovCards;
    for (const auto& entry:plan.openvinoDevices)
        if (!preferredOv(entry.first)[0].empty()) ovCards.push_back(entry.first);
    std::vector<int> cards;
    for (int card=0;card<16;++card) {
        if (std::any_of(cudaPresets.begin(),cudaPresets.end(),[&](auto id){
            return allowed(onCard(*vc::hybridRoute(id),card));
        })) cards.push_back(card);
    }
    const int preferred=std::find(cards.begin(),cards.end(),overlay.preferredCard)!=cards.end()?
        overlay.preferredCard:cards.empty()?-1:cards.front();
    auto cpuChoice=std::find_if(cpuPresets.begin(),cpuPresets.end(),[&](auto id){
        return available(id)==Block::None;
    });
    l.text("inference.current",200,18,w-277,40,tr("已确认")+"   "+activeProfile(plan),14,palette.green,600,2);

    // The current draft is independent of the server profile until the next session.
    const bool showRocm=rocm || std::any_of(plan.stageOptions.begin(),plan.stageOptions.end(),[](const auto& choices) {
        return std::find(choices.begin(),choices.end(),"r")!=choices.end();
    });
    const float col=showRocm?(w-92)/6:(w-84)/5;
    auto mode=[&](int i,const std::string& key,const std::string& title,bool chosen,bool enabled,Action action) {
        const float x=26+(col+8)*i;
        l.button(key,x,68,col,42,title,action,enabled,chosen&&enabled?Style::Soft:Style::Outline,title,chosen&&enabled);
        if (chosen && enabled) l.box(key+".selected",x+20,107,col-40,3,palette.accent,1.5f);
    };
    mode(0,"inference.follow",tr("服务端默认"),follow,true,[base]{
        overlay.profile.clear();
        overlay.stages=vc::hybridRoute(base).value_or(Route{"c","c","c"});
    });
    Route cudaChoice=stages;
    if (preferred>=0 && (gpu<0 || !allowed(stages))) {
        for (auto id:{"cuda-all-e","cuda-all-d","cuda-all-f","cuda-all","cuda-all-g"}) {
            cudaChoice=onCard(*vc::hybridRoute(id),preferred);
            if (allowed(cudaChoice)) break;
        }
    }
    mode(1,"inference.cuda",plan.rtxDevices.empty()?"CUDA":"NVIDIA",!follow&&gpu>=0,preferred>=0,[cudaChoice]{chooseRoute(cudaChoice);});
    const auto ovChoice=!experimental && ov>=0 && allowed(stages)?stages:ovCards.empty()?Route{}:preferredOv(ovCards.front());
    const bool newOv=ov<0 && std::find(plan.qualityTiers.begin(),plan.qualityTiers.end(),"e")!=plan.qualityTiers.end();
    mode(2,"inference.ov","OpenVINO",!follow&&!experimental&&ov>=0,!ovChoice[0].empty(),
        [ovChoice,newOv]{chooseRoute(ovChoice,newOv?'e':0);});
    mode(3,"inference.cpu","CPU",!follow&&cpu,cpuChoice!=cpuPresets.end(),
        [id=cpuChoice!=cpuPresets.end()?*cpuChoice:"cpu",keep=cpu && allowed(stages)]{
            chooseRoute(keep?overlay.stages:*vc::hybridRoute(id));
        });
    auto firstNpu=std::find_if(npuRoutes.begin(),npuRoutes.end(),allowed);
    mode(4,"inference.npu",tr("NPU 实验性"),!follow&&npu&&!rocm,firstNpu!=npuRoutes.end(),
         [firstNpu]{if(firstNpu!=npuRoutes.end()) chooseRoute(*firstNpu);});

    if (showRocm) {
        const auto first=std::find_if(rocmRoutes.begin(),rocmRoutes.end(),allowed);
        mode(5,"inference.rocm",tr("ROCm 实验性"),!follow&&rocm,first!=rocmRoutes.end(),
             [first]{if(first!=rocmRoutes.end()) chooseRoute(*first);});
    }
    if (experimental) {
        l.text("experimental.device",26,126,174,39,rocm?"ROCm · MIGraphX":"OpenVINO · NPU",15,palette.ink,600);
        l.text("experimental.route",200,126,w-226,39,routeSummary(stages),15,palette.muted,550,2);
    } else if (ov>=0) {
        Choices names;
        std::vector<Route> routes;
        int index=-1;
        for (int card:ovCards) {
            if (card==ov) index=int(names.size());
            names.push_back(ovCardLabel(plan,card));
            auto candidate=stages;
            for (auto& token:candidate) if (vc::ovIndex(token)==ov)
                token="v"+std::to_string(card)+token.back();
            routes.push_back(allowed(candidate)?candidate:preferredOv(card));
        }
        l.text("inference.gpu.title",26,126,146,39,tr("显卡"),15,palette.ink,600);
        inferencePicker(l,"inference.gpu",178,126,w-204,tr("显卡"),ovCardLabel(plan,ov),names,index,
            [routes](int i){chooseRoute(routes.at(i));});
    } else if (gpu>=0) {
        Choices names;
        int index=-1;
        for (int card:cards) {
            if (card==gpu) index=int(names.size());
            names.push_back(cardLabel(plan,card));
        }
        l.text("inference.gpu.title",26,126,146,39,tr("显卡"),15,palette.ink,600);
        inferencePicker(l,"inference.gpu",178,126,w-204,tr("显卡"),cardLabel(plan,gpu),names,index,
            [cards](int i){chooseRoute(onCard(overlay.stages,cards.at(i)));});
    } else {
        l.text("inference.engine",26,126,150,39,cpu?tr("运行时"):tr("自定义"),15,palette.ink,600);
        l.text("inference.engine.detail",177,126,w-203,39,cpu&&preset=="cpu"?"OpenVINO":
            cpu&&preset=="ort"?"ONNX Runtime":cpu&&preset=="cpu-compact"?"ONNX Runtime + OpenVINO":
            tr("各阶段单独设置"),15,palette.muted,550,2);
    }
    const float foot=inferenceHeight()-104;
    if (plan.runtimeControls && !overlay.runtime.empty()) {
        const bool gpuChoice=gpu>=0 && !plan.rtxDevices.empty();
        Choices providers={"auto","torch","ort","ov"};
        if (!plan.rtxDevices.empty() || overlay.runtime=="rtx")
            providers.insert(providers.begin()+1,"rtx");
        if (gpuChoice) {
            providers={"auto","rtx"};
            for (std::string id:{"torch","ort","ov"})
                if (overlay.runtime==id || plan.selection(selected,shared,id,v.model())==Block::None)
                    providers.push_back(id);
        }
        const float width=(w-132-8*(providers.size()-1))/float(providers.size());
        l.text("runtime.title",26,177,72,38,tr("运行时"),14,palette.ink,600);
        float x=106;
        for (const auto& id:providers) {
            const auto label=id=="auto"?tr("自动（推荐）"):runtimeLabel(id);
            const bool chosen=overlay.runtime==id;
            const bool enabled=id=="auto" || plan.selection(selected,shared,id,v.model())==Block::None;
            l.button("runtime."+id,x,177,width,38,"",[id]{overlay.runtime=id;},enabled,
                chosen&&enabled?Style::Soft:Style::Outline,tr("运行时")+"  "+label,chosen);
            l.text("runtime."+id+".caption",x+2,177,width-4,38,runtimeLabel(id),14,
                !enabled?palette.muted:chosen?palette.accent:palette.ink,chosen?650:500,1);
            if (chosen) l.box("runtime.selected",x+14,212,width-28,3,enabled?palette.accent:palette.red,1.5f);
            x+=width+8;
        }
    }
    const float shift=overlay.runtime.empty()?0.f:46.f;
    const auto effective=follow?base:selected;
    const bool warm=(overlay.weights.empty() || overlay.weights==plan.weights) && (!plan.runtimeControls || (effective==plan.profile &&
        (overlay.runtime==plan.runtime || overlay.runtime==plan.runtimePreference))) &&
        std::find(plan.warmProfiles.begin(),plan.warmProfiles.end(),effective)!=plan.warmProfiles.end();
    const auto status=blocked!=Block::None?routeReason(blocked):warm?tr("已加载"):
        shared && (!follow || (!overlay.weights.empty() && overlay.weights!=plan.weights))?
            tr("尚未预热，可能需要等待服务端空闲"):"";
    const auto group=rocm?tr("ROCm · 实验性"):npu?tr("NPU · 实验性"):cpu?tr("CPU 模式"):ov<0&&gpu<0&&preferred>=0?gpuLabel(preferred)+" · "+tr("质量预设"):tr("质量预设");
    l.text("inference.tiers",26,176+shift,202,32,group,16,palette.ink,650);
    l.text("inference.status",224,176+shift,w-250,32,status,13,blocked!=Block::None?palette.red:warm?palette.green:palette.muted,500,2);
    const int count=experimental||ov>=0?4:cpu?3:5;
    const float cell=(w-52-8*(count-1))/count;
    for (int i=0;i<count;++i) {
        const std::string id=experimental?vc::profileId(experimentalRoutes[i]):ov>=0?ovPresets[i]:cpu?cpuPresets[i]:cudaPresets[i];
        const auto route=experimental?experimentalRoutes[i]:ov>=0?ovRoute(ov,id):onCard(*vc::hybridRoute(id),gpu>=0?gpu:std::max(0,preferred));
        const auto key="preset."+id;
        const bool chosen=route==stages;
        const auto why=available(vc::profileId(route));
        const bool enabled=why==Block::None;
        const float x=26+(cell+8)*i;
        const auto caption=experimental?tr(i==0?"内容特征":i==1?"音高检测":i==2?"解码器":"全部阶段"):ov>=0?ovTier(id):tierLabel(id);
        const auto caution=tierCaution(id);
        const auto note=!enabled?routeReason(why==Block::Runtime?Block::Missing:why):
            !caution.empty()?caution:chosen?(follow?tr("服务端默认"):tr("已选择")):
            (id=="cuda-all-e" || id=="ov-balanced" || (id=="ov-cpu-f32" && !allowed(ovRoute(ov,"ov-balanced"))))?tr("推荐"):"";
        presetButton(l,key,x,214+shift,cell,caption,note,chosen,enabled,[route]{chooseRoute(route);});
    }
    const bool showQuality=gpu<0 && !plan.qualityTiers.empty();
    l.button("inference.advanced",26,287+shift,showQuality?195:w-52,42,"",[]{overlay.advanced=!overlay.advanced;},true,
        Style::Plain,tr("高级设置"));
    l.icon("advanced.arrow",38,299+shift,18,overlay.advanced?"M6 15l6-6 6 6":"M6 9l6 6 6-6",palette.accent);
    l.text("advanced.title",66,287+shift,220,42,tr("高级设置"),15,palette.ink,600);
    if (overlay.advanced) stageControls(l,w,plan,optionsFor(plan,shared),shift);
    if (showQuality) {
        Choices labels;
        std::vector<char> codes;
        int index=-1;
        for (char t:tierCodes) {
            if (plan.blocked(vc::profileId(stages,t),shared)!=Block::None) continue;
            if (t==vc::profileTier(effective)) index=int(labels.size());
            const auto id=cudaPresets[tierCodes.find(t)];
            const auto caution=tierCaution(id);
            labels.push_back(tierLabel(id)+(caution.empty()?"":" · "+caution));
            codes.push_back(t);
        }
        const auto current=index<0?tr("自动"):tierLabel(cudaPresets[tierCodes.find(codes.at(index))]);
        const auto caution=index<0?std::string{}:tierCaution(cudaPresets[tierCodes.find(codes.at(index))]);
        l.text("inference.quality.title",226,287+shift,w-460,42,caution.empty()?tr("质量预设"):caution,14,palette.ink,600,2);
        inferencePicker(l,"inference.quality",w-221,288+shift,195,tr("质量预设"),
            current,labels,index,[codes](int i){chooseRoute(overlay.stages,codes.at(i));});
    } else if (!overlay.advanced) l.text("advanced.summary",238,287+shift,w-278,42,tr("分别选择每个阶段的设备和精度"),14,palette.muted,500,2);
    if (!overlay.weights.empty()) weightControls(l,w,foot-77,plan,v.model());
    l.box("inference.rule",26,foot+6,w-52,1,palette.line);
    const bool readOnly=client.prefs && client.prefs->status()==vc::Preferences::Status::ReadOnly;
    l.text("inference.selected",26,foot+15,w-199,30,(follow?tr("跟随服务端"):tr("所选方案"))+"   "+presetLabel(effective),
        15,blocked==Block::None?palette.accent:palette.red,600);
    l.text("inference.scope",26,foot+46,w-199,34,readOnly?tr("仅此窗口生效，下次开始转换时使用"):
        tr("保存在本机，下次开始变声或文件转换时生效"),13,palette.muted);
    l.button("inference.save",w-164,foot+28,138,45,tr("确认选择"),[]{
        const auto now=client.read();
        const auto& plan=now.connection.inference;
        if (now.running || plan.beatrice || (plan.runtimeControls && overlay.runtime.empty()) ||
            (!overlay.weights.empty() && !plan.offersWeights(overlay.weights)) ||
            plan.selection(overlay.profile,client.options.shared,overlay.runtime,now.model())!=Block::None) return;
        client.desktop.hybridProfile=overlay.profile;
        if (plan.runtimeControls) client.desktop.hybridRuntime=overlay.runtime;
        if (!overlay.weights.empty()) client.desktop.hybridWeights=overlay.weights;
        client.captureSettings();
        { std::lock_guard lock(client.mutex); client.queuePrediction(); }
        overlay.dismiss();
    },!v.running && blocked==Block::None && (overlay.weights.empty() || plan.offersWeights(overlay.weights)),Style::Primary);
}

std::string rtfText(double ratio);
void inferenceStrip(Layout& l,float w,const View& v) {
    const auto& h=v.connection;
    const auto& p=v.progress;
    const bool running=v.streaming && p.phase=="running" && !v.commandPending && !p.passthrough;
    const auto& saved=h.inference.beatrice?client.desktop.beatriceProfile:client.desktop.hybridProfile;
    const auto& load=h.load;
    const auto number=[](double n,const char* unit) {
        return n<0?std::string("—"):std::to_string(static_cast<int>(std::round(n)))+unit;
    };
    l.box("voice.strip",0,0,w,69,palette.paper,14,true);
    l.tile("voice.cover.tile",12,9,51,palette.tint,10);
    if (auto art=liveArt.bind(v.artwork(h.slot)))
        l.ui.image("voice.cover").stream(art).position(l.left+12*l.s,l.top+9*l.s)
            .size(51*l.s,51*l.s).cover().radius(10*l.s).build();
    else l.icon("voice.wave",23,20,29,"M3 10v4 M7.5 6v12 M12 3v18 M16.5 8v8 M21 10v4",palette.accent);
    const bool hybrid=h.backend=="hybrid";
    const bool loadVisible=load.cpu>=0 || load.gpu>=0 || load.memory>=0 || load.vram>=0;
    const float split=w-(loadVisible?516:330);
    l.text("voice.name",74,7,split-84,29,h.slot<0?tr("暂无可选模型"):h.modelName.empty()?"#"+std::to_string(h.slot):h.modelName,17,palette.ink,650);
    const auto base=h.inference.followProfile();
    const auto current=!hybrid?(vc::isBeatriceBackend(h.backend)?"Beatrice V2":h.backend=="official"?"Official":
        h.vccProvider.empty()?"VCC Legacy":"VCC v3")+std::string("   ·   ")+product::computeLabel(h):
        h.inference.beatrice?"Beatrice  ·  "+beatriceDevice(h.inference,v.running?h.inference.profile:saved.empty()?base:saved):
        v.running && p.phase!="connecting"?activeProfile(h.inference):
        saved.empty()?tr("跟随服务端")+"  ·  "+presetLabel(base.empty()?h.inference.profile:base):
        tr("所选方案")+"  "+presetLabel(saved);
    l.text("voice.profile",74,35,split-82,25,current,13,palette.accent,550);
    l.box("voice.rule",split,12,1,45,palette.line);
    if (running) {
        l.text("voice.compute",split+13,7,196,27,tr("本次推理")+"  "+number(p.server.processing," ms")+
            "  ·  RTF "+rtfText(p.server.rtf),13,p.server.rtf>1?palette.red:palette.ink,600);
        l.text("voice.queue",split+13,34,196,26,tr("推理排队")+"  "+number(p.server.workerQueue," ms")+
            (load.capacity>0?"    "+tr("共享")+" "+std::to_string(load.active)+"/"+std::to_string(load.capacity):""),13,palette.muted);
    } else {
        l.text("voice.state",split+12,7,188,27,stateText(v),15,h.ready?palette.green:palette.muted,600);
        l.text("voice.engine",split+12,34,188,26,hybrid?"RVC Hybrid":tr("音频分块")+"   "+blockLabel(h.tuning.chunk),13,palette.muted);
    }
    if (loadVisible) {
        l.box("voice.separator",split+207,12,1,45,palette.line);
        l.text("voice.usage",split+218,7,184,27,"CPU "+number(load.cpu,"%")+"  GPU "+number(load.gpu,"%"),13,palette.ink,600);
        l.text("voice.memory",split+218,34,184,26,tr("可用")+"  RAM "+number(load.memory<0?-1:load.memory/1024,"G")+
            "  VRAM "+number(load.vram<0?-1:load.vram/1024,"G"),13,palette.muted);
    }
    l.button("voice.settings",w-108,hybrid?3:14,98,hybrid?30:40,tr("模型设置"),[]{client.settings();},
        !v.running || v.streaming,Style::Soft);
    if (hybrid) l.button("inference.open",w-108,36,98,30,tr("推理设置"),[]{overlay.begin(Panel::Inference);},
                         !v.running || v.canChangeProfile(),Style::Outline);
}
