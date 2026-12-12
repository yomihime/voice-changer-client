#include "hotkeys.hpp"
#include <cassert>
#include <fstream>
#include <map>

namespace vc {
namespace fs=std::filesystem;
namespace {
HWND sink=nullptr;
std::map<int,UINT> registered;
UINT blocked=0;
unsigned attempts=0;
BOOL WINAPI add(HWND window,int id,UINT mods,UINT key) {
    assert(IsWindow(window) && !IsWindowVisible(window));
    assert(mods&MOD_NOREPEAT);
    UINT chord=MAKELONG(mods&~MOD_NOREPEAT,key);
    ++attempts;
    if (chord==blocked) return FALSE;
    for (const auto& pair:registered) assert(pair.second!=chord);
    bool inserted=registered.emplace(id,chord).second;
    assert(inserted);
    sink=window;
    return TRUE;
}
BOOL WINAPI removeBinding(HWND window,int id) {
    assert(window==sink);
    auto erased=registered.erase(id);
    assert(erased==1);
    return TRUE;
}
int idOf(UINT chord) {
    for (const auto& pair:registered) if (pair.second==chord) return pair.first;
    return 0;
}
void dispatch(int id,UINT chord) {
    // Invoke only this test's message-only window procedure, without keyboard
    // input, posting system events, or registering an OS shortcut.
    auto proc=reinterpret_cast<WNDPROC>(GetWindowLongPtrW(sink,GWLP_WNDPROC));
    CallWindowProcW(proc,sink,WM_HOTKEY,id,chord);
}
std::string bytes(const fs::path& file) {
    std::ifstream in(file,std::ios::binary);
    return {std::istreambuf_iterator<char>(in),{}};
}
}

struct HotkeysTest {
    static void run(const fs::path& dir) {
        const auto file=dir/"hotkeys.json";
        constexpr UINT a=MAKELONG(MOD_CONTROL|MOD_SHIFT,'A'),b=MAKELONG(MOD_ALT,VK_F3);
        constexpr UINT c=MAKELONG(MOD_ALT|MOD_CONTROL,VK_NUMPAD4),d=MAKELONG(MOD_SHIFT,VK_F24);
        Hotkeys::Bindings first{a,b},swapped{b,a};
        {
            Hotkeys hotkeys(dir,add,removeBinding);
            assert(!hotkeys.poll() && hotkeys.error(2).empty() && !fs::exists(file) && attempts==0);
            assert(!hotkeys.save({a,a},2).empty());
            assert(!hotkeys.save({MAKELONG(0,'Q')},0).empty());
            assert(!hotkeys.save({MAKELONG(MOD_CONTROL,VK_F12)},1).empty());
            assert(!hotkeys.save({MAKELONG(MOD_WIN,'Z')},2).empty());
            for (auto key:{'1','2','3','4','O'})
                assert(hotkeys.save({UINT(MAKELONG(MOD_CONTROL,key))},2).find(L"Reserved")!=std::wstring::npos);
            assert(attempts==0 && !fs::exists(file));
            assert(hotkeys.writable() && hotkeys.apply(first,2).empty() && attempts==2);
            assert(hotkeys.bindings()==first);
            hotkeys.editing(true);
            dispatch(idOf(a),a);
            assert(!hotkeys.poll());
            hotkeys.editing(false);
            assert(registered.size()==2 && idOf(a) && idOf(b));
            int wakes=0;
            hotkeys.onReady([&]{++wakes;});
            dispatch(idOf(b),a);
            dispatch(0,0);
            assert(!hotkeys.poll() && wakes==0);
            dispatch(idOf(a),a);
            dispatch(idOf(b),b|MOD_NOREPEAT);
            assert(wakes==2 && hotkeys.poll()==HotAction::ToggleLive &&
                   hotkeys.poll()==HotAction::Previous && !hotkeys.poll());
            assert(hotkeys.save(swapped,0).empty() && attempts==2);
            dispatch(idOf(a),a);
            assert(hotkeys.poll()==HotAction::Previous);

            auto original=bytes(file);
            auto previous=registered;
            blocked=d;
            assert(!hotkeys.save({c,d},2).empty());
            assert(registered==previous && bytes(file)==original);
            blocked=0;
            // Prevent atomic replacement, while still allowing reads.
            HANDLE held=CreateFileW(file.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
            assert(held!=INVALID_HANDLE_VALUE);
            auto failed=hotkeys.save({c,d},1);
            CloseHandle(held);
            assert(!failed.empty() && registered==previous && bytes(file)==original);
            Hotkeys second(dir,add,removeBinding);
            assert(!second.error(0).empty() && !second.save({},2).empty());
            assert(registered==previous && bytes(file)==original);
        }
        assert(registered.empty() && !IsWindow(sink));
        {
            blocked=b;
            Hotkeys loaded(dir,add,removeBinding);
            assert(!loaded.error(0).empty() && loaded.error(1)!=loaded.error(2));
            assert(!idOf(b) && idOf(a));
            std::optional<HotAction> delivered;
            loaded.onReady([&]{delivered=loaded.poll();});
            dispatch(idOf(a),a);
            assert(delivered==HotAction::Previous);
            blocked=0;
            assert(loaded.save(swapped,2).empty() && loaded.error(2).empty());
            int oldId=idOf(a);
            assert(loaded.save({},2).empty() && registered.empty());
            delivered.reset();
            dispatch(oldId,a);
            assert(!delivered && !loaded.poll());
            Hotkeys::Bindings all{},changed{};
            for (UINT i=0;i<all.size();++i) {
                all[i]=MAKELONG(MOD_CONTROL|MOD_SHIFT,'A'+i);
                changed[i]=MAKELONG(MOD_ALT|MOD_SHIFT,'A'+i);
            }
            assert(loaded.save(all,2).empty() && loaded.save(changed,2).empty());
            assert(registered.size()==changed.size());
            for (UINT i=0;i<changed.size();++i) {
                dispatch(idOf(changed[i]),changed[i]);
                assert(delivered==HotAction(i));
            }
            assert(loaded.save({},0).empty());
        }
        {
            Hotkeys cleared(dir,add,removeBinding);
            assert(cleared.error(1).empty() && registered.empty());
        }
        for (std::string invalid:{"{",R"({"format":"vc-hotkeys-1","bindings":{"toggleLive":-1}})",
                                 R"({"format":"vc-hotkeys-1","bindings":{"record":4299227142}})"}) {
            std::ofstream(file,std::ios::binary)<<invalid;
            Hotkeys damaged(dir,add,removeBinding);
            assert(!damaged.error(2).empty() && !damaged.save(first,0).empty());
            assert(registered.empty() && bytes(file)==invalid);
        }
    }
};
}

int main() {
    namespace fs=std::filesystem;
    auto dir=fs::temp_directory_path()/("vc-hotkeys-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    if (!fs::create_directory(dir)) return 1;
    vc::HotkeysTest::run(dir);
    fs::remove(dir/"hotkeys.json");
    fs::remove(dir);
}
