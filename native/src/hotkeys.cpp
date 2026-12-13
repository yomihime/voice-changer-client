#include "hotkeys.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <deque>
#include <fstream>
#include <utility>
#include <vector>

namespace vc {
namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;
struct Label {
    const wchar_t *zh,*ja,*en;
    const wchar_t* operator()(int lang) const { return lang==1?ja:lang==2?en:zh; }
};
constexpr Label unavailable{L"无法启用全局快捷键",L"ショートカットを有効にできません",L"Global shortcuts unavailable"};
constexpr Label invalid{L"hotkeys.json 无效，已保留原文件",L"hotkeys.json が無効です。元のファイルを保持しました",L"Invalid hotkeys.json. Original file preserved."};
constexpr Label conflict{L"组合键已被占用，请更换",L"使用中です。別のキーを選択してください",L"Shortcut unavailable. Choose another."};
constexpr Label duplicate{L"与其他操作重复，请更换",L"他の操作と重複しています",L"Already assigned to another action."};
constexpr Label reserved{L"客户端已使用，请更换",L"アプリ内で使用中です。別のキーを選んでください",L"Reserved by the app. Choose another."};
constexpr Label writeError{L"保存失败，请检查配置目录权限",L"保存できません。フォルダーの権限を確認してください",L"Cannot save. Check folder permissions."};
constexpr Label readOnly{L"其他窗口正在使用快捷键配置",L"別のウィンドウがショートカット設定を使用中です",L"Another window is using these settings."};
struct Action { const char* name; Label text; };
constexpr Action actions[]={
    {"toggleLive",{L"开始 / 停止变声",L"リアルタイム変換の開始・停止",L"Start / stop live conversion"}},
    {"previous",{L"上一个模型",L"前のモデル",L"Previous model"}},
    {"next",{L"下一个模型",L"次のモデル",L"Next model"}},
    {"pitchDown",{L"降低音高",L"ピッチを下げる",L"Pitch down"}},
    {"pitchUp",{L"提高音高",L"ピッチを上げる",L"Pitch up"}},
    {"bypass",{L"切换直通",L"パススルー切替",L"Toggle bypass"}},
    {"record",{L"开始 / 停止录音",L"録音の開始・停止",L"Start / stop recording"}},
    {"reset",{L"清理缓冲",L"バッファ消去",L"Clear buffer"}},
};
constexpr int count=static_cast<int>(HotAction::Reset)+1;
static_assert(std::size(actions)==count);

// The low and high words follow WM_HOTKEY's modifier / virtual-key layout.
struct Key { UINT value; std::wstring name; };
const Key modifiers[]={
    {MOD_CONTROL|MOD_SHIFT,L"Ctrl + Shift"},{MOD_CONTROL|MOD_ALT,L"Ctrl + Alt"},
    {MOD_ALT|MOD_SHIFT,L"Alt + Shift"},{MOD_CONTROL|MOD_ALT|MOD_SHIFT,L"Ctrl + Alt + Shift"},
    {MOD_CONTROL,L"Ctrl"},{MOD_ALT,L"Alt"},{MOD_SHIFT,L"Shift"}
};
const std::vector<Key>& keys() {
    static const auto result=[] {
        std::vector<Key> list;
        for (UINT c='A';c<='Z';++c) list.push_back({c,std::wstring(1,wchar_t(c))});
        for (UINT c='0';c<='9';++c) list.push_back({c,std::wstring(1,wchar_t(c))});
        for (UINT c=VK_F1;c<=VK_F24;++c)
            if (c!=VK_F12) list.push_back({c,L"F"+std::to_wstring(c-VK_F1+1)});
        for (UINT c=VK_NUMPAD0;c<=VK_NUMPAD9;++c) list.push_back({c,L"Num "+std::to_wstring(c-VK_NUMPAD0)});
        return list;
    }();
    return result;
}
bool localShortcut(UINT chord) {
    UINT key=HIWORD(chord);
    return LOWORD(chord)==MOD_CONTROL && ((key>='1' && key<='4') || key=='O');
}
bool supported(UINT chord) {
    if (localShortcut(chord)) return false;
    return std::any_of(std::begin(modifiers),std::end(modifiers),[&](auto& m){return m.value==LOWORD(chord);}) &&
           std::any_of(keys().begin(),keys().end(),[&](auto& k){return k.value==HIWORD(chord);});
}
std::wstring describe(int row,Label message,int language) {
    return std::wstring(actions[row].text(language))+L"  ·  "+message(language);
}
std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    int size=WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    std::string result(size,'\0');
    WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),result.data(),size,nullptr,nullptr);
    return result;
}
}

struct Hotkeys::State {
    fs::path file;
    decltype(&RegisterHotKey) bind;
    decltype(&UnregisterHotKey) unbind;
    HWND window=nullptr;
    HANDLE lock=INVALID_HANDLE_VALUE;
    Bindings saved{},ids{};
    std::deque<HotAction> pending;
    std::function<void()> notify;
    bool editing=false,damaged=false,otherWriter=false;

    State(fs::path dir,decltype(bind) add,decltype(unbind) remove)
        :file(dir/"hotkeys.json"),bind(add),unbind(remove) {
        WNDCLASSW wc{};
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"VoiceChangerNative.Hotkeys";
        wc.lpfnWndProc=receive;
        if (!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return;
        window=CreateWindowExW(0,wc.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,this);
        if (!window) return;
        std::error_code ec;
        fs::create_directories(dir,ec);
        lock=CreateFileW((dir/L".hotkeys.lock").c_str(),GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,
                         FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_DELETE_ON_CLOSE,nullptr);
        if (lock==INVALID_HANDLE_VALUE) {
            otherWriter=GetLastError()==ERROR_SHARING_VIOLATION;
            if (otherWriter) return;
        }
        try {
            if (!fs::exists(file)) return;
            if (fs::file_size(file)>16384) throw std::runtime_error("Invalid size");
            std::ifstream in(file,std::ios::binary);
            auto config=Json::parse(in);
            const auto& entries=config.at("bindings");
            if (config.at("format")!="vc-hotkeys-1" || !entries.is_object())
                throw std::runtime_error("Invalid format");
            Bindings loaded{};
            for (int i=0;i<count;++i) {
                auto it=entries.find(actions[i].name);
                if (it==entries.end()) continue;
                if (!it->is_number_unsigned() || it->get<uint64_t>()>0xffffffffu ||
                    !supported(it->get<UINT>())) throw std::runtime_error("Invalid shortcut");
                loaded[i]=it->get<UINT>();
                if (std::count(loaded.begin(),loaded.end(),loaded[i])!=1)
                    throw std::runtime_error("Duplicate shortcut");
            }
            saved=loaded;
        } catch (...) { damaged=true; return; }
        // A conflict on startup must not disable unrelated bindings.
        for (int i=0;i<count;++i)
            if (saved[i] && acquire(i+1,saved[i])) ids[i]=i+1;
    }
    ~State() {
        for (auto id:ids) if (id) unbind(window,id);
        if (window) DestroyWindow(window);
        if (lock!=INVALID_HANDLE_VALUE) CloseHandle(lock);
    }
    bool acquire(UINT id,UINT chord) {
        return bind(window,id,LOWORD(chord)|MOD_NOREPEAT,HIWORD(chord))!=FALSE;
    }
    static LRESULT CALLBACK receive(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
        if (msg==WM_NCCREATE) {
            auto context=reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams;
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(context));
        }
        if (msg!=WM_HOTKEY) return DefWindowProcW(hwnd,msg,wp,lp);
        auto self=reinterpret_cast<State*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (!self || !wp || self->editing) return 0;
        for (int i=0;i<count;++i) {
            if (self->ids[i]!=wp || self->saved[i]!=(UINT(lp)&~UINT(MOD_NOREPEAT))) continue;
            try {
                if (self->pending.size()<32) self->pending.push_back(HotAction(i));
                if (self->notify) self->notify();
            } catch (...) { self->pending.clear(); }
            break;
        }
        return 0;
    }
    std::wstring status(int language) const {
        if (!window) return unavailable(language);
        if (otherWriter) return readOnly(language);
        if (damaged) return invalid(language);
        if (lock==INVALID_HANDLE_VALUE) return writeError(language);
        for (int i=0;i<count;++i)
            if (saved[i] && !ids[i]) return describe(i,conflict,language);
        return {};
    }
    void persist(const Bindings& next) {
        Json values=Json::object();
        for (int i=0;i<count;++i) if (next[i]) values[actions[i].name]=next[i];
        Json config={{"format","vc-hotkeys-1"},{"bindings",values}};
        auto tmp=file;
        tmp+=L".tmp";
        std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        out<<config.dump(2)<<'\n';
        out.close();
        if (!out || !MoveFileExW(tmp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot save hotkeys");
    }
};

Hotkeys::Hotkeys(fs::path dir):Hotkeys(std::move(dir),RegisterHotKey,UnregisterHotKey) {}
Hotkeys::Hotkeys(fs::path dir,decltype(&RegisterHotKey) add,decltype(&UnregisterHotKey) remove)
    :state_(std::make_unique<State>(std::move(dir),add,remove)) {}
Hotkeys::~Hotkeys()=default;
void Hotkeys::onReady(std::function<void()> callback) { state_->notify=std::move(callback); }
std::optional<HotAction> Hotkeys::poll() {
    if (state_->pending.empty()) return std::nullopt;
    auto result=state_->pending.front();
    state_->pending.pop_front();
    return result;
}
std::string Hotkeys::error(int language) const { return utf8(state_->status(language)); }

std::wstring Hotkeys::save(const Bindings& next,int language) {
    auto& state=*state_;
    if (!state.window || state.damaged || state.lock==INVALID_HANDLE_VALUE) return state.status(language);
    for (int i=0;i<count;++i) {
        if (!next[i]) continue;
        if (localShortcut(next[i])) return describe(i,reserved,language);
        if (!supported(next[i])) return describe(i,unavailable,language);
        if (std::find(next.begin(),next.begin()+i,next[i])!=next.begin()+i) return describe(i,duplicate,language);
    }
    // Keep all existing registrations until every new key and the file have
    // succeeded. Swapping two actions only changes the dispatch table.
    Bindings staged{};
    auto contains=[](const Bindings& set,UINT id){return std::find(set.begin(),set.end(),id)!=set.end();};
    auto releaseUnused=[&](const Bindings& from,const Bindings& keep) {
        for (auto id:from) if (id && !contains(keep,id)) state.unbind(state.window,id);
    };
    for (int i=0;i<count;++i) {
        if (!next[i]) continue;
        for (int j=0;j<count;++j) if (state.saved[j]==next[i]) staged[i]=state.ids[j];
        if (staged[i]) continue;
        UINT id=1;
        while (contains(staged,id) || contains(state.ids,id)) ++id;
        if (!state.acquire(id,next[i])) {
            releaseUnused(staged,state.ids);
            return describe(i,conflict,language);
        }
        staged[i]=id;
    }
    try { state.persist(next); }
    catch (...) {
        releaseUnused(staged,state.ids);
        return writeError(language);
    }
    releaseUnused(state.ids,staged);
    state.ids=staged;
    state.saved=next;
    state.pending.clear();
    return {};
}

std::vector<Hotkeys::Option> Hotkeys::choices(bool modifier) {
    std::vector<Option> out;
    auto append=[&](const Key& k){out.push_back({k.value,utf8(k.name)});};
    if(modifier) for(auto& k:modifiers) append(k);
    else for(auto& k:keys()) append(k);
    return out;
}
std::string Hotkeys::actionName(int index,int language) {
    return index>=0 && index<count?utf8(actions[index].text(language)):"";
}
Hotkeys::Bindings Hotkeys::bindings() const { return state_->saved; }
bool Hotkeys::writable() const {
    return state_->window && !state_->damaged && state_->lock!=INVALID_HANDLE_VALUE;
}
void Hotkeys::editing(bool active) { state_->editing=active; state_->pending.clear(); }
std::string Hotkeys::apply(const Bindings& next,int language) { return utf8(save(next,language)); }
} // namespace vc
