#include "backend.hpp"
#include "wav_header.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <cctype>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

namespace vc {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
constexpr std::size_t maxFrames = 240000;
constexpr std::size_t maxEncoded = maxFrames * 2 / 3 * 4;
constexpr DWORD modelChunk = 1024 * 1024;
constexpr int maxExtraFrames = 480000;
constexpr int maxCrossfadeFrames = 48000;

void check(bool success) {
    if (!success) {
        const auto code = GetLastError();
        throw std::runtime_error("WinHTTP error " + std::to_string(code));
    }
}

void require(bool valid, const char* message) {
    if (!valid) throw std::runtime_error(message);
}

// Missing or invalid fields never silently select a working device or session.
const Json& field(const Json& object, const char* name) {
    static const Json missing;
    const auto it = object.find(name);
    return it == object.end() ? missing : *it;
}

std::string label(const Json& value) {
    if (!value.is_string()) return {};
    const auto& text = value.get_ref<const std::string&>();
    if (text.size() > 128 || std::any_of(text.begin(), text.end(),
            [](unsigned char c) { return c < 32 || c == 127; })) return {};
    return text;
}

bool metadataText(const std::string& text, bool multiline) {
    // Input is UTF-8 (JSON or the UTF-16 file dialog). Count code points, not bytes.
    std::size_t count = 0;
    for (unsigned char c : text) {
        if ((c < 32 || c == 127) && !(multiline && (c == '\n' || c == '\r' || c == '\t')))
            return false;
        if ((c & 0xc0) != 0x80) ++count;
    }
    return count <= (multiline ? 2048 : 128);
}

std::string metadata(const Json& value, bool multiline) {
    if (!value.is_string()) return {};
    const auto& text = value.get_ref<const std::string&>();
    return metadataText(text, multiline) ? text : std::string{};
}

std::string filename(const Json& value) {
    if (!value.is_string()) return {};
    const auto& path = value.get_ref<const std::string&>();
    const auto name = path.substr(path.find_last_of("/\\") + 1);
    if (name.size() > 1024 || name == "." || name == ".." || name.find(':') != std::string::npos
        || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        return {};
    return name;
}

bool integer(const Json& value, int min, int max = std::numeric_limits<int>::max()) {
    if (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(max))
        return false;
    return value.is_number_integer() && value >= min && value <= max;
}

const ModelSlot* findSlot(const ServerInfo& info, int slot) {
    if (info.catalog)
        for (const auto& item : info.catalog->models)
            if (item.slot == slot) return &item;
    return nullptr;
}

bool contains(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

std::vector<std::string> labels(const Json& values) {
    std::vector<std::string> result;
    if (!values.is_array() || values.size() > 64) return result;
    for (const auto& item : values) {
        auto value = label(item);
        if (value.empty()) return {};
        if (!contains(result, value)) result.push_back(std::move(value));
    }
    return result;
}

std::string extension(const fs::path& path);

double measurement(const Json& object,const char* key,double upper=1.e9) {
    const auto& value=field(object,key);
    return value.is_number() && value>=0 && value<=upper ? value.get<double>() : -1;
}

ServerLoad loadSnapshot(const Json& host) {
    const auto& session=field(host,"audio_session");
    const auto& load=field(session,"load");
    ServerLoad result{measurement(load,"cpu_percent",100),measurement(load,"gpu_percent",100),
        measurement(load,"memory_free_mib"),measurement(load,"vram_free_mib")};
    const auto& capacity=field(session,"shared_capacity");
    if (integer(capacity,1,5) && integer(field(session,"shared_active"),0,capacity.get<int>())) {
        result.capacity=capacity.get<int>();
        result.active=field(session,"shared_active").get<int>();
    }
    return result;
}

// Several different stage assignments have the same device summary. Use
// the profile and, when published, both requested and effective stage maps.
bool hybridDevices(const std::string& summary,std::vector<std::string> expected={}) {
    std::vector<std::string> seen;
    for (size_t start=0;;) {
        auto end=summary.find('+',start);
        auto id=summary.substr(start,end-start);
        if (id!="ROCm" && id!="NPU" && id!="CUDA" && id!="CPU" && (id.rfind("GPU.",0)!=0 || ovIndex("v"+id.substr(4)+"a")<0))
            return false;
        if (seen.size()==3 || std::find(seen.begin(),seen.end(),id)!=seen.end()) return false;
        seen.push_back(id);
        if (end==std::string::npos) break;
        start=end+1;
    }
    if (expected.empty()) return true;
    std::sort(seen.begin(),seen.end());
    std::sort(expected.begin(),expected.end());
    expected.erase(std::unique(expected.begin(),expected.end()),expected.end());
    return seen==expected;
}

bool consistentRoute(const Json& pipeline,const HybridRoute& route,bool strict) {
    const auto& fallback=field(pipeline,"fallback");
    if (!fallback.is_null() && fallback!="" && fallback!=false) return false;
    const auto& requested=field(pipeline,"requested");
    const auto& stages=field(pipeline,"stages");
    std::vector<std::string> devices;
    int index=0;
    for (const char* key:{"vec","f0","rvc"}) {
        const auto& option=route[index++];
        const int card=cudaIndex(option);
        const int ovCard=ovIndex(option);
        const std::string target=option=="r"?"ROCm":option=="n"?"NPU":ovCard>=0?"GPU."+std::to_string(ovCard):card>=0?"CUDA":"CPU";
        const auto& actual=field(stages,key);
        if (!requested.is_null() && field(requested,key)!=(option=="o"?"ORT":target))
            return false;
        if ((!stages.is_null() || strict) && field(actual,"device")!=target)
            return false;
        if (strict || !field(actual,"deviceId").is_null()) {
            const auto& device=field(actual,"deviceId");
            if (card>=0 ? !integer(device,card,card) : !device.is_null()) return false;
        }
        if (strict && field(actual,"precision")!=(card>=0 || ovCard>=0?option.substr(option.size()-1):"a"))
            return false;
        devices.push_back(target);
    }
    return hybridDevices(label(field(pipeline,"device")),devices);
}

ModelDescriptor descriptor(const Json& item, const ModelSlot& model, bool legacyCatalog) {
    const auto& d = field(item, "descriptor");
    if (field(item, "voiceChangerType") == "BeatriceV2") {
        const std::string format=model.isONNX?"onnx":"zip";
        if (legacyCatalog || field(d, "family") != "BeatriceV2" || field(d, "format") != format
            || model.revision.empty() || extension(fs::u8path(model.modelFile)) != "."+format
            || (model.isONNX && !contains(labels(field(d,"backends")),"hybrid")))
            return {};
        return {"BeatriceV2", format, label(field(d, "version")), label(field(d, "precision")),
            labels(field(d, "backends")), labels(field(d, "parameters"))};
    }
    const std::string format = model.isONNX ? "onnx" : "pth";
    if (legacyCatalog && !item.contains("descriptor")) {
        // Preserve pre-descriptor controls, never infer support for new operations.
        ModelDescriptor old{"RVC", format, "", "", {"legacy"}, {"pitch", "index", "protect", "detector"}};
        old.legacyCatalog = true;
        if (!model.isONNX) old.backends.push_back("official");
        return old;
    }
    const auto& revision = field(item, "revision");
    if (!legacyCatalog && (revision.is_null() || revision == "")
        && (d.is_null() || (d.is_object() && d.empty()))) {
        // The runtime can still be healthy when the library cannot safely inspect
        // a legacy slot. Never infer a writable descriptor from its runtime.
        ModelDescriptor unversioned;
        unversioned.playbackOnly = true;
        return unversioned;
    }
    if (field(d, "family") != "RVC" || field(d, "format") != format || model.revision.empty())
        return {}; // Keep the occupied slot visible, but decline unsupported operations.
    return {"RVC", format, label(field(d, "version")), label(field(d, "precision")),
        labels(field(d, "backends")), labels(field(d, "parameters")),
        legacyCatalog ? std::vector<std::string>{} : labels(field(d, "convertTo")), false, legacyCatalog};
}

void readCatalog(ServerInfo& result, const Json& info) {
    auto catalog = std::make_shared<Catalog>();
    result.catalog = catalog;
    const auto& capabilities = field(info, "clientCapabilities");
    result.hybridRvcV2 = result.backend=="hybrid" && field(capabilities,"hybridRvcV2")==true;
    const bool legacyCatalog = !capabilities.contains("modelFormats");
    if (!legacyCatalog) catalog->rvcFormats = labels(field(field(capabilities, "modelFormats"), "RVC"));
    catalog->beatriceFormats = labels(field(field(capabilities, "modelFormats"), "BeatriceV2"));
    if (result.backend == "hybrid") {
        const bool pth = !legacyCatalog && field(capabilities, "hybridPthImport") == true
                         && contains(catalog->rvcFormats, "pth");
        catalog->rvcFormats = !legacyCatalog && contains(catalog->rvcFormats, "onnx")
            ? std::vector<std::string>{"onnx"} : std::vector<std::string>{};
        if (pth) catalog->rvcFormats.push_back("pth");
        if (legacyCatalog || field(capabilities,"hybridBeatrice")!=true) catalog->beatriceFormats.clear();
        catalog->coverUpload = field(capabilities, "coverUpload") == true;
    }
    for (const auto& item : field(info, "modelSlots")) {
        const auto& id = field(item, "slotIndex");
        if (!integer(id, 0, 499) || field(item, "voiceChangerType").is_null()) continue;
        catalog->occupied.push_back(id.get<int>());
        if (field(item, "voiceChangerType") != "RVC" && field(item, "voiceChangerType") != "BeatriceV2") continue;
        const auto& rate = field(item, "samplingRate");
        require(!findSlot(result, id.get<int>()), "Duplicate model slot");
        catalog->models.push_back({id.get<int>(), integer(rate, 1) ? rate.get<int>() : 0,
            metadata(field(item, "name"), false), filename(field(item, "iconFile")),
            filename(field(item, "modelFile")), filename(field(item, "indexFile")),
            field(item, "f0") == true || field(item, "f0") == 1, field(item, "isONNX") == true,
            metadata(field(item, "description"), true), label(field(item, "revision"))});
        auto& entry=catalog->models.back();
        entry.descriptor = descriptor(item, entry, legacyCatalog);
        entry.hybridRvcV2 = result.hybridRvcV2;
        if (result.backend=="hybrid" && entry.beatrice()) {
            entry.hybridBeatrice=contains(catalog->beatriceFormats,entry.descriptor.format);
            const auto& ms=field(item,"beatriceBlockMs");
            if (entry.isONNX) entry.beatriceBlockMs=integer(ms,1,200)?ms.get<int>():-1;
        }
        if (!entry.beatrice()) {
            if (result.backend=="hybrid" && field(item,"runtimes").is_array())
                entry.runtimes=labels(item.at("runtimes"));
            entry.embedder=label(field(item,"embedder"));
            entry.overrideEmbedder=label(field(item,"override_embedder"));
            if(integer(field(item,"embChannels"),1,4096)) entry.channels=item.at("embChannels").get<int>();
            if(integer(field(item,"embOutputLayer"),1,128)) entry.layer=item.at("embOutputLayer").get<int>();
            entry.projection=field(item,"useFinalProj")==true;
            entry.canOverride=field(item,"embedderOptions").is_array();
            if(entry.canOverride) entry.embedders=labels(item.at("embedderOptions"));
            if(field(info,"modelSlotIndex")==entry.slot)
                entry.activeOverride=label(field(field(info,"pipelineInfo"),"activeEmbedderOverride"));
        }
        if (entry.beatrice() || result.backend == "hybrid") {
            const auto& speakers = field(item, "speakers");
            if (speakers.is_object() && speakers.size() <= 256) {
                for (std::size_t i = 0; i < speakers.size(); ++i) {
                    const auto id = std::to_string(i);
                    if (!speakers.contains(id)) { entry.speakers.clear(); break; }
                    auto name = metadata(speakers.at(id), false);
                    entry.speakers.push_back(name.empty() ? "#" + id : name);
                }
            }
        }
        // An existing slot may predate the editor's length and control-character
        // limits. A cover-only change must never clear rejected text fields.
        entry.metadataEditable=!entry.descriptor.playbackOnly
            && (!item.contains("description") || item.at("description")==entry.description)
            && (!item.contains("name") || item.at("name")==entry.name);
    }
    // A directory with an incomplete or unsupported model still occupies a slot.
    auto& used = catalog->occupied;
    const auto& disk = field(info, "occupiedModelSlots");
    if (disk.is_array()) {
        for (const auto& entry : disk)
            if (integer(entry, 0, 499)) used.push_back(entry.get<int>());
    }
    for (const auto& item : field(info,"unavailableModelSlots")) {
        const auto& id=field(item,"slotIndex");
        if (integer(id,0,499) && std::find(used.begin(),used.end(),id.get<int>())!=used.end())
            catalog->unavailable.emplace(id.get<int>(),std::make_pair(
                metadata(field(item,"name"),false),label(field(item,"voiceChangerType"))));
    }
    std::sort(used.begin(), used.end());
    used.erase(std::unique(used.begin(), used.end()), used.end());
    catalog->gpus.push_back({-1, "CPU"});
    const auto& gpus = field(info, "gpus");
    if (gpus.is_array()) {
        require(gpus.size() <= 256, "Invalid GPU list");
        for (const auto& gpu : gpus) {
            const auto& id = field(gpu, "id");
            if (!integer(id, 0)) continue;
            catalog->gpus.push_back({id.get<int>(), label(field(gpu, "name"))});
        }
    }
    if (result.backend == "legacy")
        catalog->detectors = {"rmvpe_onnx", "rmvpe", "fcpe", "harvest", "dio", "crepe", "crepe_tiny", "crepe_full"};
    else if (result.backend == "official")
        catalog->detectors = {"rmvpe", "fcpe", "pm"};
    else if (result.backend == "hybrid")
        catalog->detectors = {"rmvpe_onnx"};

    auto& tuning = result.tuning;
    tuning.chunk = static_cast<int>(result.blockFrames / 128);
    const auto& tran = field(info, "tran");
    if (isBeatriceBackend(result.backend) || result.inference.beatrice) {
        result.hybridWideWindows=result.inference.beatrice;
        const auto& speaker = field(info, "dstId");
        const auto& slot = field(info, "modelSlotIndex");
        const auto* active = integer(slot, 0, 499) ? findSlot(result, slot.get<int>()) : nullptr;
        if (!active || !active->beatrice() || (result.inference.beatrice && !active->beatriceChunk(tuning.chunk))
            || !integer(tran, -24, 24) || active->speakers.empty()
            || !integer(speaker, 0, int(active->speakers.size()) - 1)) return;
        tuning.tran = tran.get<int>();
        tuning.speaker = speaker.get<int>();
        result.tuningAvailable = true;
        return;
    }
    const auto& extra = field(info, "extraConvertSize");
    const auto& crossfade = field(info, "crossFadeOverlapSize");
    const auto& threshold = field(info, "silentThreshold");
    if (integer(extra, 0)) tuning.extraFrames = extra.get<int>();
    if (integer(crossfade, 0)) tuning.crossfadeFrames = crossfade.get<int>();
    if (threshold.is_number()) tuning.silentThreshold = threshold.get<double>();
    const auto& gpu = field(info, "gpu");
    const auto& index = field(info, "indexRatio");
    const auto& protect = field(info, "protect");
    tuning.f0Detector = label(field(info, "f0Detector"));
    if (!gpus.is_array() || !integer(gpu, -9999) || !integer(tran, -1000, 1000)
        || !index.is_number() || !protect.is_number() || tuning.f0Detector.empty()) return;
    tuning.gpu = std::max(-1, gpu.get<int>());
    tuning.tran = tran.get<int>();
    tuning.indexRatio = index.get<double>();
    tuning.protect = protect.get<double>();
    if (result.backend == "hybrid") {
        const auto& speaker = field(info, "dstId");
        const auto& mix = field(info, "rmsMixRate");
        result.hybridContext = field(field(info, "clientCapabilities"), "hybridContext") == true;
        result.hybridWideWindows = field(field(info, "clientCapabilities"), "hybridWideWindows") == true;
        result.hybridWindow = result.hybridWideWindows && result.hybridContext &&
            field(field(info, "clientCapabilities"), "hybridWindow") == true;
        result.hybridPredict=result.hybridWindow && field(field(info,"clientCapabilities"),"hybridPredict")==true;
        result.hybridMultiBlockFade = result.hybridContext && !result.inference.beatrice &&
            field(field(info, "clientCapabilities"), "hybridMultiBlockFade") == true;
        result.hybridLongContext = result.hybridContext && field(field(info, "clientCapabilities"), "hybridLongContext") == true;
        if (!integer(speaker, 0, 255) || !mix.is_number() || mix < 0 || mix > 1
            || tuning.f0Detector != "rmvpe_onnx" || !validHybridContext(tuning.extraFrames, tuning.crossfadeFrames, result.hybridLongContext, result.hybridWideWindows)
            || (!result.hybridContext && (tuning.extraFrames != 7680 || tuning.crossfadeFrames != 2400))) return;
        tuning.speaker = speaker.get<int>();
        tuning.rmsMixRate = mix.get<double>();
        if (info.contains("indexScope")) {
            const auto& scope = field(info, "indexScope");
            if (!scope.is_string() || !Tuning::validIndexScope(scope.get<std::string>())) return;
            tuning.indexScope = scope.get<std::string>();
        }
        if (info.contains("volumeMode")) {
            const auto& mode = field(info, "volumeMode");
            if (!mode.is_string() || !Tuning::validVolumeMode(mode.get<std::string>())) return;
            tuning.volumeMode = mode.get<std::string>();
        }
        if (info.contains("rmvpeThreshold")) {
            const auto& threshold = field(info, "rmvpeThreshold");
            if (!threshold.is_number() || threshold < 0 || threshold > 1) return;
            tuning.rmvpeThreshold = threshold.get<double>();
        }
    }
    result.tuningAvailable = !catalog->detectors.empty();
}

std::string encodeBytes(const BYTE* data, DWORD bytes) {
    DWORD capacity = ((bytes + 2) / 3) * 4 + 1;
    std::string text(capacity, '\0');
    require(CryptBinaryToStringA(data, bytes,
        CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, text.data(), &capacity) != FALSE,
        "Base64 encoding failed");
    text.resize(capacity);
    return text;
}

std::string encode(const std::vector<std::int16_t>& pcm) {
    return encodeBytes(reinterpret_cast<const BYTE*>(pcm.data()), static_cast<DWORD>(pcm.size() * 2));
}

std::vector<std::int16_t> quantize(const float* mono, std::size_t frames) {
    require(mono && frames && frames <= maxFrames, "Invalid PCM block");
    std::vector<std::int16_t> pcm(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        require(std::isfinite(mono[i]), "Non-finite PCM sample");
        const double value = std::clamp(mono[i], -1.f, 1.f);
        // Match Math.round, including negative half-way values.
        pcm[i] = static_cast<std::int16_t>(std::floor(value * (value < 0 ? 32768 : 32767) + 0.5));
    }
    return pcm;
}

std::vector<float> samples(const std::vector<std::int16_t>& pcm, std::size_t expected, bool variable) {
    require(variable || pcm.size() == expected, "PCM frame count mismatch");
    std::vector<float> output(pcm.size());
    std::transform(pcm.begin(), pcm.end(), output.begin(), [](std::int16_t sample) {
        return sample / (sample < 0 ? 32768.f : 32767.f);
    });
    return output;
}

std::vector<float> decodeOutput(const Json& value, std::size_t expected, bool variable) {
    require(value.is_string(), "Missing PCM output");
    const auto& text = value.get_ref<const std::string&>();
    require(!text.empty() && text.size() <= maxEncoded && text.size() % 4 == 0,
        "Invalid PCM response length");
    std::vector<std::int16_t> pcm((text.size() / 4 * 3 + 1) / 2);
    DWORD bytes = static_cast<DWORD>(pcm.size() * 2);
    require(CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), CRYPT_STRING_BASE64,
        reinterpret_cast<BYTE*>(pcm.data()), &bytes, nullptr, nullptr) && bytes >= 4 && bytes % 2 == 0,
        "Invalid mono PCM response");
    pcm.resize(bytes / 2);
    // Crypt32 also accepts whitespace and trailing junk. Require canonical base64.
    require(encode(pcm) == text, "Invalid PCM base64");
    return samples(pcm, expected, variable);
}

// Windows x64 is little endian. Copy bytes to avoid unaligned loads and aliasing.
constexpr std::size_t headerBytes = 64;
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
std::string pcmPacket(const std::string& epoch, std::uint32_t revision, std::uint64_t sequence,
                      const std::vector<std::int16_t>& input, PlaybackMetrics metrics) {
    require(sequence > 0 && sequence <= UINT32_MAX, "Audio sequence exhausted");
    std::string packet = "VCP1" + epoch;
    const std::uint32_t fields[]{revision, std::uint32_t(sequence), std::uint32_t(input.size())};
    const float values[]{metrics.previousRoundtrip, metrics.playbackQueue, metrics.monitorQueue, metrics.inputDropped};
    packet.append(reinterpret_cast<const char*>(fields), sizeof(fields));
    packet.append(reinterpret_cast<const char*>(values), sizeof(values));
    packet.append(reinterpret_cast<const char*>(input.data()), input.size() * 2);
    return packet;
}

std::vector<float> pcmResponse(const std::string& request, const std::string& response,
                               std::size_t frames, bool variable, ServerMetrics* server) {
    require(response.size() >= headerBytes && response.compare(0, 44, request, 0, 44) == 0,
        "Stale VCC audio response");
    std::uint32_t count;
    std::memcpy(&count, response.data() + 44, sizeof(count));
    require(count > 0 && count <= maxFrames && response.size() == headerBytes + count * 2,
        "Invalid mono PCM response");
    float values[4];
    std::memcpy(values, response.data() + 48, sizeof(values));
    for (float value : values)
        require(std::isfinite(value) && (value == -1 || value >= 0), "Invalid VCC metric");
    std::vector<std::int16_t> pcm(count);
    std::memcpy(pcm.data(), response.data() + headerBytes, count * 2);
    require(response.size() != request.size() ||
        std::memcmp(response.data() + headerBytes, request.data() + headerBytes, count * 2) != 0 ||
        std::all_of(pcm.begin(), pcm.end(), [](auto s){ return s == 0; }), "Unchanged PCM: possible passThrough");
    if (server) *server = {values[0], values[1], values[2], values[3]};
    return samples(pcm, frames, variable);
}

bool deviceBusy(const Json& runtime) {
    return field(runtime, "active") != false || field(runtime, "ownsAudio") != false;
}

// A single outstanding WinHTTP operation per request. Callers wait synchronously
// but can abandon that operation on stop. WinHTTP owns this context (including
// send/read buffers) from callback registration until HANDLE_CLOSING.
struct Transfer {
    std::string body;
    char chunk[16384];
    bool socket = false;
    std::atomic<WINHTTP_WEB_SOCKET_BUFFER_TYPE> type{WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE};
    std::atomic<DWORD> bytes{0};
    std::atomic<DWORD> error{0};
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    ~Transfer() {
        if (event) CloseHandle(event);
    }

    static void CALLBACK complete(HINTERNET, DWORD_PTR context, DWORD status,
                                  void* data, DWORD length) noexcept {
        auto* transfer = reinterpret_cast<Transfer*>(context);
        if (!transfer) return;
        switch (status) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            delete transfer;
            return;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            transfer->error = static_cast<WINHTTP_ASYNC_RESULT*>(data)->dwError;
            break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
            if (transfer->socket) {
                auto* read = static_cast<WINHTTP_WEB_SOCKET_STATUS*>(data);
                transfer->bytes = read->dwBytesTransferred;
                transfer->type = read->eBufferType;
            } else {
                transfer->bytes = length;
            }
            break;
        case WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            break;
        default:
            return;
        }
        SetEvent(transfer->event);
    }
};

std::string extension(const fs::path& path) {
    auto ext = path.extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
    return ext;
}

bool readServerDevices(const Json& list, std::vector<ServerAudioDevice>& devices) {
    if (!list.is_array() || list.size() > 4096) return false;
    for (const auto& item : list) {
        const auto& index = field(item, "index");
        auto name = metadata(field(item, "name"), false);
        const auto api = label(field(item, "hostAPI"));
        if (!integer(index, 0) || name.empty() || (item.contains("hostAPI") && api.empty())) return false;
        // Windows can expose the same endpoint through several different APIs.
        if (!api.empty()) name += " [" + api + "]";
        devices.push_back({index.get<int>(), std::move(name)});
    }
    std::sort(devices.begin(), devices.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return std::adjacent_find(devices.begin(), devices.end(),
        [](const auto& a, const auto& b) { return a.id == b.id; }) == devices.end();
}

ServerDeviceInfo describeServerDevice(const Json& host, const Json& info) {
    ServerDeviceInfo d;
    const auto& runtime = field(info, "serverDeviceRuntimeInfo");
    d.hostBusy = deviceBusy(field(host, "server_device"));
    d.enabled = field(info, "enableServerAudio") == 1;
    d.requested = field(info, "serverAudioStated") == 1;
    d.active = field(runtime, "active") == true;
    d.ownsAudio = field(runtime, "ownsAudio") == true;
    d.state = label(field(runtime, "state"));
    if (integer(field(runtime, "epoch"), 0)) d.epoch = runtime.at("epoch").get<int>();
    if (d.state == "error") {
        d.error = metadata(field(runtime, "lastLoopError"), true);
        if (d.error.empty()) d.error = metadata(field(runtime, "lastCallbackError"), true);
        if (d.error.empty()) d.error = "Server Device error";
    }
    const auto readInt = [&](const char* key, int& out, int min) {
        const auto& value = field(info, key);
        if (!integer(value, min)) return false;
        out = value.get<int>();
        return true;
    };
    const auto readGain = [&](const char* key, double& out) {
        const auto& value = field(info, key);
        if (!value.is_number()) return false;
        out = value.get<double>();
        return std::isfinite(out);
    };
    readInt("inputSampleRate", d.inputRate, 1);
    readInt("outputSampleRate", d.outputRate, 1);
    d.available = readInt("serverReadChunkSize", d.chunk, 1)
        && readInt("serverAudioSampleRate", d.rate, 1)
        && readInt("serverInputDeviceId", d.input, -1)
        && readInt("serverOutputDeviceId", d.output, -1)
        && readInt("serverMonitorDeviceId", d.monitor, -1)
        && readGain("serverInputAudioGain", d.inputGain)
        && readGain("serverOutputAudioGain", d.outputGain)
        && readGain("serverMonitorAudioGain", d.monitorGain)
        && readServerDevices(field(info, "serverAudioInputDevices"), d.inputs)
        && readServerDevices(field(info, "serverAudioOutputDevices"), d.outputs)
        && integer(field(info, "enableServerAudio"), 0, 1) && integer(field(info, "serverAudioStated"), 0, 1)
        && field(runtime, "active").is_boolean() && field(runtime, "ownsAudio").is_boolean() && !d.state.empty()
        && field(field(host, "audio_session"), "version") == 1
        // A local Host can advertise its listener without restricting local controls.
        // Remote probes also require LAN pairing and an explicit grant below.
        && (!field(host, "lan").contains("server_device_control")
            || field(host.at("lan"), "server_device_control") == true);
    return d;
}

ServerInfo describe(const Json& host, const Json& info) {
    ServerInfo result;
    result.instance = label(field(host, "instance_id"));
    result.serverVersion = label(field(host, "server_version"));
    const auto& installed = field(host,"engines");
    if (installed.is_array() && installed.size()==1) {
        result.engineId=label(field(installed.front(),"engine_id"));
        result.engineVersion=label(field(installed.front(),"version"));
    }
    result.generation = field(field(host, "worker"), "generation").get<int>();
    result.modelManagement = field(field(host, "model_management"), "version") == 1
        && field(field(host, "audio_session"), "version") == 1;
    require(field(info, "status") == "OK" && field(info, "modelSlots").is_array()
            && field(field(info, "clientCapabilities"), "audioEpoch") == true,
        "Incompatible VCC /info");
    const auto& chunk = field(info, "serverReadChunkSize");
    require(chunk.is_number_integer() && chunk >= 1 && chunk <= 1875, "Invalid VCC block size");
    result.blockFrames = chunk.get<std::size_t>() * 128;
    result.serverDevice = describeServerDevice(host, info);
    result.busy = field(info, "enableServerAudio") != 0 || field(info, "serverAudioStated") != 0
        || deviceBusy(field(info, "serverDeviceRuntimeInfo")) || result.serverDevice.hostBusy;
    require(field(info, "passThrough").is_boolean(), "Unknown passThrough state");
    result.passthrough = field(info, "passThrough") == true;

    const auto& slot = field(info, "modelSlotIndex");
    const auto& pipeline = field(info, "pipelineInfo");
    const auto& model = field(host, "model");
    result.backend = label(field(pipeline, "backend"));
    if (result.backend=="legacy" && label(field(pipeline,"nativeEngine")).rfind("rvcn-3.",0)==0) {
        const auto provider=label(field(pipeline,"executionProvider"));
        if (provider=="DirectML" || provider=="CPU") result.vccProvider=provider;
    }
    result.rvcBackend = label(field(info, "rvcBackend"));
    const auto& engines = field(host, "engines");
    const bool hybrid = engines.is_array() && engines.size() == 1
        && field(engines.front(), "engine_id") == "rvc-hybrid";
    if (hybrid || result.backend == "hybrid" || result.rvcBackend == "hybrid") {
        require(hybrid && result.rvcBackend == "hybrid" && result.backend == "hybrid",
            "Hybrid engine mismatch");
        result.serverDevice.available = false;
        result.load=loadSnapshot(host);
        auto& plan=result.inference;
        plan.profile=label(field(pipeline,"profile"));
        const auto& caps=field(pipeline,"inference");
        if (field(caps,"version")==1 && field(caps,"cuda").is_boolean()) {
            plan.policy=label(field(caps,"policy"));
            plan.cuda=field(caps,"cuda")==true;
            plan.profiles=labels(field(caps,"profiles"));
            plan.sharedProfiles=labels(field(caps,"sharedProfiles"));
            plan.warmProfiles=labels(field(caps,"warmProfiles"));
            plan.defaultProfile=label(field(caps,"defaultProfile"));
            if (field(caps,"runtimes").is_array() && field(caps,"family")!="BeatriceV2") {
                plan.runtimeControls=true;
                plan.autoQuality=field(caps,"autoQuality")==true;
                plan.runtime=label(field(caps,"runtime"));
                plan.tensorRtx=field(pipeline,"accelerator")=="tensorrt-rtx";
                plan.liveProfiles=labels(field(caps,"liveProfiles"));
                plan.liveWindow=field(caps,"liveWindow")==true;
                plan.liveWeights=field(caps,"liveWeights")==true;
                const auto& slots=field(caps,"liveSlots");
                if (slots.is_array()) for (const auto& id:slots)
                    if (integer(id,0,9999)) plan.liveSlots.push_back(id.get<int>());
                plan.runtimePreference=label(field(caps,"runtimePreference"));
                const auto& choices=field(caps,"weightOptions");
                if (choices.is_object()) {
                    plan.contentWeights=labels(field(choices,"vec"));
                    plan.pitchWeights=labels(field(choices,"f0"));
                    plan.defaultWeights=label(field(caps,"defaultWeights"));
                    plan.weights=label(field(caps,"weights"));
                    plan.effectiveWeights=label(field(caps,"effectiveWeights"));
                    require(plan.offersWeights(plan.defaultWeights) && plan.offersWeights(plan.weights),
                            "Hybrid weights unavailable");
                    auto known=[](auto& ids,bool content) {
                        ids.erase(std::remove_if(ids.begin(),ids.end(),[content](const auto& id) {
                            return !validWeights(content?id+".full":"full."+id);
                        }),ids.end());
                    };
                    known(plan.contentWeights,true);
                    known(plan.pitchWeights,false);
                }
                plan.runtimes=labels(field(caps,"runtimes"));
                plan.sharedRuntimes=labels(field(caps,"sharedRuntimes"));
                plan.cudaRuntimes=field(caps,"cudaRuntimes").is_array()?labels(caps.at("cudaRuntimes")):plan.runtimes;
                if (field(pipeline,"ready")==true)
                    require(validRuntime(plan.runtimePreference) &&
                        (plan.runtimePreference=="auto" || (plan.runtimePreference==plan.runtime &&
                            (plan.runtimePreference=="rtx")==plan.tensorRtx)),
                        "Hybrid runtime readback failed");
            }
            // An empty library has no loaded pipeline to report yet. The
            // first selection uses the advertised startup profile, subject
            // to model-dependent automatic CUDA quality negotiation.
            if (slot == -1 && field(pipeline,"ready")==false && plan.profile.empty()
                    && hybridRoute(plan.defaultProfile))
                plan.profile=plan.defaultProfile;
            const auto& options=field(caps,"stageOptions");
            plan.stageControls=options.is_object();
            if (plan.stageControls) for (const auto& tier:labels(field(caps,"qualityTiers")))
                if (tier.size()==1 && std::string_view("aedfg").find(tier[0])!=std::string_view::npos)
                    plan.qualityTiers.push_back(tier);
            for (int i=0;i<3;++i)
                for (auto& option:labels(field(options,stageNames[i])))
                    if (validOption(i,option)) plan.stageOptions[i].push_back(option);
            const auto& cards=field(caps,"cudaDevices");
            if (cards.is_array()) for (const auto& card:cards) {
                const auto& id=field(card,"id");
                if (integer(id,0,15) && field(card,"rtx")==true) plan.rtxDevices.push_back(id.get<int>());
                if (integer(id,0,15)) plan.cudaDevices.emplace(id.get<int>(),label(field(card,"name")));
            }
            const auto& ovCard=field(caps,"openvinoDevices");
            if (ovCard.is_array()) for (const auto& card:ovCard) {
                const auto& id=field(card,"id");
                if (integer(id,0,15)) plan.openvinoDevices.emplace(id.get<int>(),label(field(card,"name")));
            }
            if (field(pipeline,"ready")==true) {
                const auto route=hybridRoute(plan.profile);
                const bool mix=plan.profile.rfind("mix-",0)==0;
                plan.beatrice=field(caps,"family")=="BeatriceV2";
                if (plan.beatrice) {
                    const int ov=route?ovIndex(route->front()):-1;
                    const int id=ov>=0?ov:route?cudaIndex(route->front()):-1;
                    const std::string device=ov>=0?"GPU."+std::to_string(ov):id<0?"CPU":"CUDA";
                    require(plan.blocked(plan.profile,false)==Inference::Block::None
                        && plan.blocked(plan.defaultProfile,false)==Inference::Block::None
                        && field(pipeline,"family")=="BeatriceV2" && field(pipeline,"precision")=="fp32"
                        && (plan.profile=="cpu" || ov>=0 ? field(pipeline,"runtime")=="openvino"
                                && field(pipeline,"phasePrecision")=="fp64"
                            : field(pipeline,"runtime")=="onnxruntime")
                        && field(pipeline,"device")==device
                        && (id<0?field(pipeline,"deviceId").is_null():field(pipeline,"deviceId")==id),
                        "Hybrid profile readback failed");
                } else require(route && (!mix || plan.stageControls)
                    && consistentRoute(pipeline,*route,plan.stageControls),"Hybrid profile readback failed");
            }
        }
    }
    result.beatricePreference = label(field(info, "beatriceBackend"));
    result.device = label(field(pipeline, "device"));
    result.modelInstance = label(field(field(info, "hostRuntimeInfo"), "metricsEpoch"));
    if (hybrid && !result.modelInstance.empty() && field(pipeline, "inferenceMetricsEpoch") == result.modelInstance) {
        const auto& failures = field(pipeline, "inferenceFailureCount");
        if (integer(failures, 0)) result.inferenceFailures = failures.get<int>();
        for (auto key : {"vec", "f0", "rvc"}) {
            const auto device = label(field(field(field(pipeline, "stages"), key), "device"));
            if (device.empty()) continue;
            result.stageDevices.emplace(key, device);
            const auto& elapsed = field(field(pipeline, "stageMs"), key);
            if (elapsed.is_number() && elapsed >= 0 && elapsed < 60000)
                result.stageMs.emplace(key, elapsed.get<double>());
        }
    }
    readCatalog(result, info);
    require(field(info, "recordIO") != 1, "Stop VCC recording (recordIO) before starting");
    if (!integer(slot, 0, 499)) return result;
    result.slot = slot.get<int>();
    const auto* selected = findSlot(result, result.slot);
    if (!selected) return result;
    result.modelName = selected->name;
    if (selected->descriptor.playbackOnly) result.tuningAvailable = false;
    if (field(pipeline, "ready") != true) return result;
    // Server Device owns its sample rate. Client PCM stays locked to 48 kHz.
    const auto& d = result.serverDevice;
    require(d.enabled || d.requested || d.active || d.ownsAudio || (d.inputRate == 48000 && d.outputRate == 48000),
        "VCC input and output must both use 48000 Hz");
    // A failed Legacy detector replacement can leave the requested setting
    // and the actual pitch extractor out of sync.
    const auto& extractor = field(field(pipeline, "pitchExtractor"), "pitchExtractorType");
    result.ready = (result.backend == "legacy" || result.backend == "official"
        || (hybrid && result.inference.beatrice==selected->beatrice() && result.tuningAvailable && validChunk(result.backend, result.tuning.chunk, result.hybridWideWindows))
        || (isBeatriceBackend(result.backend) && selected->beatrice() && result.device == "cpu")) && !result.device.empty()
        && (selected->supportsBackend(result.backend) || (!hybrid && selected->descriptor.playbackOnly
            && (result.backend == "legacy" || (!selected->isONNX
                && extension(fs::u8path(selected->modelFile)) == ".pth"))))
        && (result.backend != "legacy" || extractor.is_null() || extractor == field(info, "f0Detector"))
        && field(model, "ready") == true && field(model, "slot") == slot
        && field(model, "device") == result.device && field(model, "backend") == result.backend
        && field(model, "error").is_null()
        && (field(info, "backendError").is_null() || field(info, "backendError") == "");
    return result;
}

bool sameTuning(const Tuning& a, const Tuning& b) {
    return a.gpu == b.gpu && a.tran == b.tran && a.speaker == b.speaker && a.chunk == b.chunk
        && a.extraFrames == b.extraFrames && a.crossfadeFrames == b.crossfadeFrames
        && a.volumeMode == b.volumeMode && a.rmvpeThreshold == b.rmvpeThreshold
        && a.indexScope == b.indexScope
        && a.silentThreshold == b.silentThreshold && a.rmsMixRate == b.rmsMixRate
        && a.indexRatio == b.indexRatio && a.protect == b.protect && a.f0Detector == b.f0Detector;
}

const ModelSlot& checkSlot(const ServerInfo& expected, const ServerInfo& actual, int slot) {
    const auto* before = findSlot(expected, slot);
    const auto* now = findSlot(actual, slot);
    require(before && now && now->name == before->name && now->modelFile == before->modelFile
            && now->description == before->description && now->iconFile == before->iconFile
            && now->revision == before->revision
            && now->descriptor == before->descriptor
            && now->speakers == before->speakers
            && now->indexFile == before->indexFile && now->f0 == before->f0
            && now->isONNX == before->isONNX && now->samplingRate == before->samplingRate,
        "Unknown or changed model slot");
    return *now;
}

void checkWriter(const ServerInfo& expected, const ServerInfo& actual) {
    require(expected.instance == actual.instance && expected.generation == actual.generation,
        "Host or Worker changed");
    require(!actual.busy, "Server Device enabled or busy");
    require(!actual.passthrough, "VCC passThrough enabled");
}

void checkBaseline(const ServerInfo& expected, const ServerInfo& actual) {
    checkWriter(expected, actual);
    require(actual.modelInstance == expected.modelInstance && actual.slot == expected.slot && actual.backend == expected.backend && actual.device == expected.device
            && actual.inference.sameExecution(expected.inference)
            && actual.rvcBackend == expected.rvcBackend
            && actual.beatricePreference == expected.beatricePreference
            && actual.tuningAvailable == expected.tuningAvailable && sameTuning(actual.tuning, expected.tuning),
        "Model configuration changed; refresh first");
}

ServerInfo readback(BackendClient& client, const ServerInfo& expected, int slot,
                    const Tuning* planned = nullptr) {
    // The Host samples Worker state once per second. Poll reads only, never
    // replay a write when its outcome may already be persistent.
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(4);
    for (;;) {
        auto now = client.probe();
        checkWriter(expected, now);
        require(now.slot == slot, "Model readback failed");
        checkSlot(expected, now, slot);
        if (planned) {
            require(now.modelInstance == expected.modelInstance && now.backend == expected.backend && now.tuningAvailable && sameTuning(*planned, now.tuning),
                "Model settings readback failed");
            // Hybrid schedules its stages independently. Its gpu field is a placeholder.
            const auto device = expected.backend == "hybrid" ? expected.device :
                planned->gpu < 0 ? "cpu" : "cuda:" + std::to_string(planned->gpu);
            require(now.device == device && now.inference.sameExecution(expected.inference),
                "Model device readback failed");
        }
        if (now.ready) return now;
        require(steady_clock::now() < deadline, "Updated model not ready");
        std::this_thread::sleep_for(milliseconds(200));
    }
}

void validateContext(const Tuning& tuning, bool legacy) {
    require(tuning.extraFrames == -1 || (tuning.extraFrames >= 0 && tuning.extraFrames <= maxExtraFrames),
        "Invalid extra frames");
    // Legacy runs a SOLA convolution unconditionally, Official can bypass it.
    require(tuning.crossfadeFrames == -1 || (tuning.crossfadeFrames >= (legacy ? 48 : 0)
            && tuning.crossfadeFrames <= maxCrossfadeFrames), "Invalid crossfade frames");
}

void validateSettings(const ServerInfo& current, const ModelSlot& model, const Tuning& next) {
    const auto& prior = current.tuning;
    const auto& options = *current.catalog;
    require(std::any_of(options.gpus.begin(), options.gpus.end(),
        [&](const Gpu& gpu) { return gpu.id == next.gpu; }), "Unknown GPU");
    require(next.tran >= -24 && next.tran <= 24, "Pitch must be -24 to 24");
    require(validChunk(current.backend, next.chunk, current.hybridWideWindows), "Invalid block size");
    if (current.inference.beatrice) require(model.beatriceChunk(next.chunk),"Invalid Beatrice block size");
    else if (current.backend == "hybrid")
        require(next.gpu == prior.gpu && next.f0Detector == prior.f0Detector
                && validHybridContext(next.extraFrames, next.crossfadeFrames, current.hybridLongContext, current.hybridWideWindows)
                && (current.hybridContext || (next.extraFrames == prior.extraFrames
                    && next.crossfadeFrames == prior.crossfadeFrames)),
            "Hybrid detector is fixed or context unsupported");
    require(next.indexScope == prior.indexScope || (model.supportsParameter("index_scope", current.backend)
            && Tuning::validIndexScope(next.indexScope)), "Invalid index scope");
    require(next.volumeMode == prior.volumeMode || (model.supportsParameter("volume_mode", current.backend)
            && Tuning::validVolumeMode(next.volumeMode)), "Invalid volume mode");
    require(next.rmvpeThreshold == prior.rmvpeThreshold || (model.supportsParameter("rmvpe_threshold", current.backend)
            && next.rmvpeThreshold >= 0 && next.rmvpeThreshold <= 1), "Invalid RMVPE threshold");
    require(next.rmsMixRate == prior.rmsMixRate || (model.supportsParameter("rms_mix", current.backend)
            && next.rmsMixRate >= 0 && next.rmsMixRate <= 1), "Invalid RMS mix");
    require((prior.extraFrames == -1) == (next.extraFrames == -1)
            && (prior.crossfadeFrames == -1) == (next.crossfadeFrames == -1),
        "Context settings unavailable");
    require(next.silentThreshold == prior.silentThreshold, "Worker silence threshold is read-only");
    validateContext(next, current.backend == "legacy");
    require(prior.speaker == next.speaker || (model.supportsParameter("speaker", current.backend)
            && next.speaker >= 0 && next.speaker < int(model.speakers.size())), "Invalid speaker");
    if (model.beatrice()) {
        require(next.gpu == -1 && next.f0Detector == prior.f0Detector && next.indexRatio == prior.indexRatio
                && next.protect == prior.protect && (next.tran == prior.tran || model.supportsParameter("pitch", current.backend)),
            "unsupported_model");
        return;
    }
    require(next.indexRatio >= 0 && next.indexRatio <= 1, "Invalid index ratio");
    require(next.protect >= 0 && next.protect <= 0.5, "Invalid protect value");
    require((model.supportsParameter("pitch", current.backend) || next.tran == prior.tran)
            && (model.supportsParameter("detector", current.backend) || next.f0Detector == prior.f0Detector),
        "No pitch controls for non-F0 models");
    require(std::find(options.detectors.begin(), options.detectors.end(), next.f0Detector)
            != options.detectors.end(), "Unsupported pitch detector");
    require(model.supportsParameter("index", current.backend) || next.indexRatio == prior.indexRatio
            || (model.indexFile.empty() && next.indexRatio == 0),
        "Missing RVC index");
    require(next.protect == prior.protect || model.supportsParameter("protect", current.backend),
        "Protect unavailable for this model");
    // Descriptor-aware workers skip consonant protection without a pitch track.
    require(!model.descriptor.legacyCatalog || current.backend != "legacy" || model.f0
            || next.indexRatio == 0 || next.protect == 0.5,
        "Legacy protect requires F0");
}

void checkVacant(const ServerInfo& info, int slot) {
    require(slot >= 0 && slot < 500 && info.catalog, "Invalid target slot");
    const auto& used = info.catalog->occupied;
    require(std::find(used.begin(), used.end(), slot) == used.end(), "Model slot occupied");
}

std::string modelName(std::string name, const std::string& description) {
    // Match the Worker's Unicode strip() after excluding control characters.
    const wchar_t spaces[] = L" \x0085\u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006"
        L"\u2007\u2008\u2009\u200a\u2028\u2029\u202f\u205f\u3000";
    auto wide = fs::u8path(name).wstring();
    wide.erase(0, wide.find_first_not_of(spaces));
    wide.erase(wide.find_last_not_of(spaces) + 1);
    name = fs::path(wide).u8string();
    require(!name.empty() && metadataText(name, false) && metadataText(description, true),
        "Invalid model name or description");
    return name;
}

void checkLeaf(const std::string& name) {
    require(!name.empty() && name.front() != '.' && name.back() != '.' && name.back() != ' '
            && name.find_first_of("/\\:*?\"<>|") == std::string::npos && filename(name) == name,
        "Unsafe file name");
    auto stem = fs::u8path(name.substr(0, name.find('.'))).wstring();
    stem.erase(stem.find_last_not_of(L' ') + 1);
    const auto serial = stem.size() == 4 && (_wcsnicmp(stem.c_str(), L"COM", 3) == 0
        || _wcsnicmp(stem.c_str(), L"LPT", 3) == 0) && wcschr(L"0123456789¹²³", stem[3]);
    require(!serial && _wcsicmp(stem.c_str(), L"NUL") && _wcsicmp(stem.c_str(), L"AUX")
            && _wcsicmp(stem.c_str(), L"PRN") && _wcsicmp(stem.c_str(), L"CON")
            && _wcsicmp(stem.c_str(), L"CONIN$") && _wcsicmp(stem.c_str(), L"CONOUT$"),
        "Reserved file name");
}

struct Part {
    std::string kind, name;
    std::uint64_t size;
    void validate(bool upload) const {
        checkLeaf(name);
        require(name.size() <= (upload ? 200 : 255) && size > 0, "Invalid model file name or size");
        const auto ext = extension(fs::u8path(name));
        const auto mib = std::uint64_t(modelChunk);
        if (kind == "model") {
            require((size <= 512 * mib && (ext == ".pth" || ext == ".onnx")) || (size <= 384 * mib && ext == ".zip"),
                "Invalid model file");
        } else if (kind == "calibration") {
            require(upload && size <= 16 * mib && ext == ".wav", "invalid_calibration");
        } else if (kind == "index") {
            require(size <= 2048 * mib && ext == ".index", "Invalid index file");
        } else if (kind == "icon") {
            require(size <= 4 * mib && (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".bmp"),
                "Invalid model cover");
        } else {
            require(!upload && kind == "params" && name == "params.json" && size <= mib,
                "Invalid model metadata file");
        }
    }
};

struct CloseFile {
    void operator()(HANDLE file) const noexcept {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};
using File = std::unique_ptr<void, CloseFile>;

struct Source {
    Part part;
    File file;
    Source(const std::string& kind, const fs::path& path) : part{kind, path.filename().u8string(), 0} {
        checkLeaf(part.name);
        file.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        require(file.get() != INVALID_HANDLE_VALUE && GetFileType(file.get()) == FILE_TYPE_DISK
                && GetFileInformationByHandle(file.get(), &info)
                && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
            "Cannot open model input file");
        part.size = (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        if (kind == "calibration") {
            require(extension(path) == ".wav" && part.size && part.size <= 16ull * modelChunk,
                "invalid_calibration");
            validateWav(path, true);
            part.name = "calibration.wav";
        }
        part.validate(true);
    }
};

std::vector<Part> manifest(const ModelSlot& slot, const Json& reply, bool full) {
    const auto& files = field(reply, "files");
    require(files.is_array() && files.size() <= 4, "Invalid model manifest");
    std::vector<Part> parts;
    for (const auto& item : files) {
        const auto& size = field(item, "size");
        const auto& name = field(item, "name");
        require(size.is_number_unsigned() && name.is_string(), "Invalid model manifest entry");
        Part part{label(field(item, "kind")), name.get<std::string>(), size.get<std::uint64_t>()};
        part.validate(false);
        require(std::none_of(parts.begin(), parts.end(), [&](const Part& old) { return old.kind == part.kind; }),
            "Duplicate model file");
        parts.push_back(std::move(part));
    }
    const auto matches = [&](const char* kind, const std::string& name) {
        for (const auto& part : parts)
            if (part.kind == kind) return part.name == name;
        return name.empty();
    };
    require(!slot.modelFile.empty() && matches("model", slot.modelFile)
            && (!full || (matches("index", slot.indexFile) && matches("icon", slot.iconFile)
                && matches("params", "params.json"))),
        "Model manifest differs from slot");
    return parts;
}

// A cancelled or incomplete transfer never publishes partial files. Only clean
// up the files created by this object, never recurse into a destination.
struct Staging {
    fs::path directory;
    std::vector<fs::path> files;
    explicit Staging(const fs::path& target) {
        files.reserve(4);
        directory = target.parent_path() / (L".vcc-" + std::to_wstring(GetCurrentProcessId())
            + L"-" + std::to_wstring(GetTickCount64()) + L".part");
        require(CreateDirectoryW(directory.c_str(), nullptr), "Cannot create temporary export directory");
    }
    File create(const std::string& name) {
        auto path = directory / fs::u8path(name);
        File file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        require(file.get() != INVALID_HANDLE_VALUE, "Cannot create model output file");
        files.push_back(std::move(path));
        return file;
    }
    void publish(const fs::path& target, bool full) {
        require(MoveFileW((full ? directory : files.front()).c_str(), target.c_str()),
            "Cannot publish model export; select a new destination");
        files.clear();
        if (full) directory.clear();
    }
    ~Staging() {
        for (const auto& path : files) DeleteFileW(path.c_str());
        if (!directory.empty()) RemoveDirectoryW(directory.c_str());
    }
};

} // namespace

// Keep canonical GPU 0 profiles compatible with servers without per-stage controls.
static const std::pair<const char*,HybridRoute> presets[]={
    {"cuda-all",{"g0a","g0a","g0a"}},{"cuda-all-e",{"g0e","g0a","g0a"}},
    {"cuda-all-d",{"g0e","g0a","g0d"}},{"cuda-all-f",{"g0e","g0f","g0d"}},
    {"cuda-all-g",{"g0e","g0g","g0d"}},{"cpu",{"c","c","c"}},
    {"cuda-vec",{"g0a","c","g0a"}},{"cuda",{"c","c","g0a"}},
    {"cuda-f0",{"c","g0a","c"}},{"cuda-vec-only",{"g0a","c","c"}},
    {"cuda-vec-f0",{"g0a","g0a","c"}},{"cuda-f0-rvc",{"c","g0a","g0a"}},
    {"cpu-compact",{"o","o","c"}},{"ort",{"o","o","o"}}
};

static int cardIndex(const std::string& option,char prefix) {
    if ((option.size()!=3 && option.size()!=4) || option[0]!=prefix) return -1;
    if (option.size()==3 && option[1]>='0' && option[1]<='9') return option[1]-'0';
    if (option.size()==4 && option[1]=='1' && option[2]>='0' && option[2]<='5') return 10+option[2]-'0';
    return -1;
}

int cudaIndex(const std::string& option) {return cardIndex(option,'g');}
int ovIndex(const std::string& option) {return cardIndex(option,'v');}

bool validOption(int stage,const std::string& option) {
    if (option=="r" || option=="n" || option=="c" || option=="o") return true;
    if (ovIndex(option)>=0) return option.back()=='a' || option.back()=='h';
    constexpr std::string_view precision[]{"ae","afg","ad"};
    return cudaIndex(option)>=0 && precision[stage].find(option.back())!=std::string_view::npos;
}

char profileTier(const std::string& id) {
    return id.size()>=12 && id.rfind("mix-",0)==0 && id.compare(id.size()-3,2,"-q")==0 &&
        std::string_view("aedfg").find(id.back())!=std::string_view::npos ? id.back() : 0;
}

std::optional<HybridRoute> hybridRoute(const std::string& profile) {
    if (profile.size()>21) return {};
    const auto id=profileTier(profile)?profile.substr(0,profile.size()-3):profile;
    for (const auto& item:presets) if (id==item.first) return item.second;
    if (id.size()>18 || id.rfind("mix-",0)!=0) return {};
    HybridRoute route;
    size_t cursor=4;
    for (int i=0;i<3;++i) {
        const auto next=id.find('-',cursor);
        if ((next==std::string::npos)!=(i==2)) return {};
        route[i]=id.substr(cursor,next-cursor);
        if (!validOption(i,route[i])) return {};
        cursor=next+1;
    }
    return route;
}

std::string profileId(const HybridRoute& route,char tier) {
    if (tier) return "mix-"+route[0]+"-"+route[1]+"-"+route[2]+"-q"+tier;
    for (const auto& item:presets) if (route==item.second) return item.first;
    return "mix-"+route[0]+"-"+route[1]+"-"+route[2];
}

Inference::Block Inference::blocked(const std::string& id,bool shared) const {
    const auto route=hybridRoute(id);
    if (!route || policy.size()!=3 || policy.find_first_not_of("123")!=std::string::npos)
        return Block::Unknown;
    const bool mix=id.rfind("mix-",0)==0;
    if (const char tier=profileTier(id); tier && (beatrice || !contains(qualityTiers,std::string(1,tier))))
        return Block::Missing;
    if (beatrice) {
        if (shared) return Block::Shared;
        const auto& first=route->front();
        if (!contains(profiles,id) || (id!="ort" && id!="cpu" &&
                ((cudaIndex(first)<0 && ovIndex(first)<0) || first.back()!='a' || first!=(*route)[1] || first!=(*route)[2])))
            return Block::Missing;
    }
    for (int i=0;i<3;++i) {
        const auto& option=(*route)[i];
        const bool gpu=cudaIndex(option)>=0;
        const int ovCard=ovIndex(option);
        if (ovCard>=0 && !openvinoDevices.count(ovCard)) return Block::Missing;
        if (shared && (option=="n" || option=="r")) return Block::Shared;
        if (option!="r" && option!="n" && ovCard<0 && policy[i]==(gpu?'1':'2')) return Block::Policy;
        if (gpu && !cuda) return Block::Cuda;
        if (mix && !beatrice && (!stageControls || !contains(stageOptions[i],option))) return Block::Missing;
    }
    if (!mix && !contains(profiles,id)) return Block::Missing;
    if (shared && (mix?sharedProfiles.empty():!contains(sharedProfiles,id))) return Block::Shared;
    return Block::None;
}

bool ServerInfo::canSwitchWindow(const Tuning& desired) const {
    const auto& p=inference;
    if (!p.liveWindow || !tuningAvailable || !liveRoute(p.profile) ||
        !validChunk(backend,desired.chunk,hybridWideWindows) ||
        !validHybridContext(desired.extraFrames,desired.crossfadeFrames,hybridLongContext,hybridWideWindows))
        return false;
    auto planned=tuning;
    planned.chunk=desired.chunk;
    planned.extraFrames=desired.extraFrames;
    planned.crossfadeFrames=desired.crossfadeFrames;
    return !sameTuning(planned,tuning) && sameTuning(planned,desired);
}

bool ServerInfo::liveRoute(const std::string& target,int voice) const {
    const auto& p=inference;
    if (remoteHost || !ready || busy || passthrough || backend!="hybrid" || p.beatrice ||
        !p.runtimeControls || !contains(p.liveProfiles,p.profile) || !contains(p.liveProfiles,target))
        return false;
    if (!p.tensorRtx && p.runtime!="torch" && p.runtime!="ov" && p.runtime!="ort" && p.runtime!="mixed")
        return false;
    const auto from=hybridRoute(p.profile), to=hybridRoute(target);
    if (!from || !to) return false;
    // A live tier may change precision but never move a stage to another
    // adapter or backend, even if an incompatible server offers that ID.
    for (int i=0;i<3;++i) {
        const int card=cudaIndex((*from)[i]);
        if (card>=0 ? card!=cudaIndex((*to)[i]) : (*from)[i]!=(*to)[i]) return false;
        if ((*to)[i]=="n" || (*to)[i]=="r") return false;
    }
    const auto pin=p.tensorRtx?"rtx":p.runtime=="mixed"?"auto":p.runtime;
    const auto* model=findSlot(*this,voice<0?slot:voice);
    if (voice < -1) return false;
    if (voice>=0 && (voice==slot || !model || !model->f0 || model->beatrice() || !model->supportsBackend("hybrid") ||
        std::find(p.liveSlots.begin(),p.liveSlots.end(),voice)==p.liveSlots.end())) return false;
    return p.selection(p.profile,shared,pin,findSlot(*this,slot))==Inference::Block::None &&
           p.selection(target,shared,pin,model)==Inference::Block::None;
}

bool ServerInfo::canSwitchProfile(const std::string& target) const {
    return target!=inference.profile && liveRoute(target);
}

bool ServerInfo::canSwitchLive(const std::string& target,const std::optional<Tuning>& window,
                               int voice,const std::string& weights) const {
    return (target!=inference.profile || voice>=0 || window || !weights.empty()) &&
           liveRoute(target,voice) && (!window || canSwitchWindow(*window)) &&
           (weights.empty() || (inference.liveWeights && weights!=inference.weights && inference.offersWeights(weights)));
}

bool Inference::offersWeights(const std::string& pair) const {
    if (!validWeights(pair)) return false;
    const auto split=pair.find('.');
    return contains(contentWeights,pair.substr(0,split)) && contains(pitchWeights,pair.substr(split+1));
}

bool Inference::acceptsQuality(const Inference& next) const {
    // Only the server's automatic policy may pick E or A after inspecting a
    // model. A manually pinned tier, device, or card must never change.
    if (autoQuality!=next.autoQuality) return false;
    if (profile==next.profile) return true;
    return autoQuality && ((profile=="cuda-all" && next.profile=="cuda-all-e") ||
        (profile=="cuda-all-e" && next.profile=="cuda-all")) &&
        next.blocked(next.profile,false)==Block::None;
}

Inference::Block Inference::selection(const std::string& id,bool shared,const std::string& preference,
                                      const ModelSlot* model) const {
    if (!runtimeControls || beatrice)
        return preference.empty() ? (id.empty()?Block::None:blocked(id,shared)) : Block::Unknown;
    const auto& target=id.empty()?followProfile():id;
    if (auto reason=blocked(target,shared);reason!=Block::None) return reason;
    const auto route=*hybridRoute(target);
    const auto allowed=[&](const std::string& rt) {
        return contains(runtimes,rt) && (!shared || contains(sharedRuntimes,rt))
            && (!model || !model->runtimes || contains(*model->runtimes,rt));
    };
    const int card=cudaIndex(route.front());
    const bool torch=card>=0 && allowed("torch") && contains(cudaRuntimes,"torch") &&
        std::all_of(route.begin(),route.end(),[&](const auto& t){return cudaIndex(t)==card;});
    const bool standalone=contains(cudaRuntimes,"rtx") && !contains(cudaRuntimes,"torch") &&
        !contains(cudaRuntimes,"ort");
    if (preference=="rtx" || (standalone && (preference.empty() || preference=="auto"))) {
        if ((!torch && !standalone) || !allowed("rtx") || !contains(cudaRuntimes,"rtx") ||
            std::find(rtxDevices.begin(),rtxDevices.end(),card)==rtxDevices.end()) return Block::Runtime;
        // Match the worker's single-card RTX presets, including secondary cards.
        if (card<0 || !std::all_of(route.begin(),route.end(),[&](const auto& t){return cudaIndex(t)==card;}))
            return Block::Runtime;
        auto canonical=route;
        for (auto& stage:canonical) stage=std::string("g0")+stage.back();
        const auto preset=profileId(canonical);
        const char tier=profileTier(target);
        if (preset.rfind("cuda-all",0)!=0 || (tier && tier!=(preset=="cuda-all"?'a':preset.back())) ||
            (!tier && card==0 && target.rfind("mix-",0)==0)) return Block::Runtime;
        return Block::None;
    }
    if (preference=="torch") return torch?Block::None:Block::Runtime;
    // The automatic policy may combine providers. A forced provider must
    // cover every stage, even if its CPU and CUDA paths share one library.
    const bool automatic=preference.empty() || preference=="auto";
    if (automatic && torch) return Block::None;
    for (const auto& t:route) {
        if (t=="r") {
            if (!automatic) return Block::Runtime;
            continue; // Experimental ROCm is stage controlled.
        }
        const bool gpu=cudaIndex(t)>=0;
        const std::string rt=gpu || t=="o"?"ort":"ov";
        if ((!automatic && preference!=rt) || !allowed(rt) || (gpu && !contains(cudaRuntimes,rt)))
            return Block::Runtime;
    }
    return Block::None;
}

bool ModelDescriptor::operator==(const ModelDescriptor& d) const {
    return family == d.family && format == d.format && version == d.version && precision == d.precision
        && backends == d.backends && parameters == d.parameters && convertTo == d.convertTo
        && playbackOnly == d.playbackOnly && legacyCatalog == d.legacyCatalog;
}

std::string ServerInfo::backendFor(const ModelSlot& model) const {
    if (backend == "hybrid") return backend;
    if (model.beatrice()) {
        if (slot == model.slot && isBeatriceBackend(backend)) return backend;
        return beatricePreference.empty() ? "beatrice" : beatricePreference;
    }
    return isBeatriceBackend(backend) || backend.empty() ? rvcBackend : backend;
}

bool ModelSlot::supportsBackend(const std::string& backend) const {
    if (beatrice() && backend=="hybrid")
        return hybridBeatrice && descriptor.version=="2.0.0-rc.0" && descriptor.precision=="fp32"
            && (!isONNX || beatriceBlockMs==80 || beatriceBlockMs==160 || beatriceBlockMs==200)
            && contains(descriptor.backends,backend);
    if (backend == "hybrid")
        return descriptor.family == "RVC" && descriptor.format == (isONNX ? "onnx" : "pth")
            && (descriptor.version == "v2" || descriptor.version == "v2.0"
                || descriptor.version == "v2.1" || descriptor.version == "v2.2")
            && ((f0 && samplingRate==48000) || (hybridRvcV2 && channels==768 && layer==12
                && !projection && (samplingRate==32000 || samplingRate==40000 || samplingRate==48000)))
            && contains(descriptor.backends, backend);
    if (beatrice()) return !isONNX && isBeatriceBackend(backend) && contains(descriptor.backends, backend);
    // No active pipeline yet on an empty Host. Legacy is the default there.
    const auto& kind = backend.empty() ? "legacy" : backend;
    return (kind == "legacy" || kind == "official") && contains(descriptor.backends, kind);
}

bool ModelSlot::supportsParameter(const std::string& key, const std::string& backend) const {
    if (!supportsBackend(backend) || !contains(descriptor.parameters, key)) return false;
    if (beatrice()) return key == "pitch" || (key == "speaker" && !speakers.empty());
    if (backend == "hybrid") {
        if (key == "speaker") return !speakers.empty();
        if (key == "rms_mix" || key == "volume_mode") return true;
        if (key == "rmvpe_threshold") return f0;
        if (key == "index_scope") return supportsParameter("index", backend);
        if (key == "detector") return false;
    }
    if (key == "pitch" || key == "detector") return f0;
    if (key == "index") return !indexFile.empty();
    if (key == "protect") return (backend == "legacy" || backend == "hybrid") && f0 && supportsParameter("index", backend);
    return false;
}

bool ModelSlot::canConvert(const std::string& precision, const std::string& backend) const {
    return descriptor.family == "RVC" && descriptor.format == "pth" && !isONNX
        && (backend.empty() || backend == "legacy") && supportsBackend(backend)
        && (precision == "fp32" || precision == "fp16" || precision == "int8") && contains(descriptor.convertTo, precision);
}

bool Catalog::canImport(const std::string& format) const {
    if (format == "zip") return contains(beatriceFormats, format);
    return (format == "pth" || format == "onnx") && contains(rvcFormats, format);
}

namespace {
constexpr auto invalidTarget="Invalid remote connection";

int decimal(const std::string& s,int limit) {
    require(!s.empty() && s.size()<=5 && (s.size()==1 || s[0]!='0') &&
            s.find_first_not_of("0123456789")==std::string::npos,invalidTarget);
    const int value=std::stoi(s);
    require(value<=limit,invalidTarget);
    return value;
}

// Match the Host's RFC1918 / global unicast split. Reject other special-use
// addresses, including loopback, CGNAT and documentation networks.
bool privateIPv4(const std::string& address) {
    int parts[4]{};
    std::size_t pos=0;
    for(int i=0;i<4;++i) {
        const auto end=address.find('.',pos);
        require((end==std::string::npos)==(i==3),invalidTarget);
        parts[i]=decimal(address.substr(pos,end-pos),255);
        pos=end+1;
    }
    const auto [a,b,c,d]=parts;
    if (a==10 || (a==172 && b>=16 && b<=31) || (a==192 && b==168)) return true;
    require(a!=0 && a!=127 && a<224 && !(a==100 && b>=64 && b<=127) &&
            !(a==169 && b==254) && !(a==192 && b==0 && (c==2 || (c==0 && d!=9 && d!=10))) &&
            !(a==198 && (b==18 || b==19 || (b==51 && c==100))) && !(a==203 && b==0 && c==113),
            invalidTarget);
    return false;
}

void validateDomain(const std::string& address) {
    require(address.find('.')!=std::string::npos &&
            address.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")==std::string::npos,
            invalidTarget);
    std::size_t start=0;
    for (;;) {
        const auto end=address.find('.',start);
        const auto label=address.substr(start,end-start);
        require(!label.empty() && label.size()<=63 && label.front()!='-' && label.back()!='-',invalidTarget);
        if (end==std::string::npos) {
            require(std::isalpha(static_cast<unsigned char>(label.front())) && _stricmp(label.c_str(),"localhost")!=0,
                    invalidTarget);
            return;
        }
        start=end+1;
    }
}
} // namespace

void LanTarget::validate(bool legacy) const {
    require(!address.empty() && address.size()<=253,invalidTarget);
    const bool ipv4=address.find_first_not_of("0123456789.")==std::string::npos;
    const bool lan=ipv4 && privateIPv4(address);
    if (!ipv4) validateDomain(address);
    if (legacy) require(lan && !token.empty(),invalidTarget);
    if (!lan) require(https && !token.empty(),invalidTarget);
    if (!token.empty())
        require(https && token.size()==64 && token.find_first_not_of("0123456789abcdef")==std::string::npos,
                invalidTarget);
}

LanTarget LanTarget::parse(std::string line, unsigned short& port) {
    const auto first=line.find_first_not_of(" \r\n\t");
    require(line.size()<=maxLine && first!=std::string::npos,invalidTarget);
    line.erase(0,first);
    line.erase(line.find_last_not_of(" \r\n\t")+1);
    const bool tls=line.rfind("https://",0)==0;
    const bool plain=line.rfind("http://",0)==0;
    line.erase(0,tls?8:plain?7:0);
    const auto colon=line.find(':'), space=line.find(' ');
    require(colon<space,invalidTarget);
    LanTarget out{line.substr(0,colon),space==std::string::npos?"":line.substr(space+1),!plain};
    out.validate(!tls && !plain);
    const int parsed=decimal(line.substr(colon+1,space-colon-1),65535);
    require(parsed>0,invalidTarget);
    port=static_cast<unsigned short>(parsed);
    return out;
}

std::wstring LanTarget::authorization() const {
    // Also validate programmatically constructed targets before any request.
    validate();
    if (token.empty()) return {};
    return L"Authorization: Bearer "+std::wstring(token.begin(),token.end())+L"\r\n";
}

bool LanTarget::pairedLan() const {
    return secure() && !token.empty() && address.find_first_not_of("0123456789.")==std::string::npos &&
           privateIPv4(address);
}

struct BackendClient::Connection {
    using Clock = std::chrono::steady_clock;
    Handle session{WinHttpOpen(L"VCClient/1", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC), WinHttpCloseHandle};
    Handle host{nullptr, WinHttpCloseHandle};
    Handle socket{nullptr, WinHttpCloseHandle};
    Transfer* channel = nullptr; // Owned by the WebSocket handle until HANDLE_CLOSING.
    std::string epoch;
    std::string lease;
    const unsigned short port;
    bool borrowed=false;
    bool shared = false;
    std::uint32_t revision = 0;
    std::uint64_t sequence = 0;
    bool variable = false;
    ServerInfo observed;
    std::function<bool()> stop;

    const bool remote, secure, pairedLan;
    std::wstring authorization;
    Connection(unsigned short port, std::function<bool()> cancelled, const LanTarget& target)
        : port(port), stop(std::move(cancelled)), remote(target.remote()), secure(target.secure()), pairedLan(target.pairedLan()) {
        check(session != nullptr);
        require(port != 0, "Invalid Host port");
        std::wstring address=L"127.0.0.1";
        if (remote) {
            authorization=target.authorization();
            address.assign(target.address.begin(),target.address.end());
        }
        host.reset(WinHttpConnect(session.get(), address.c_str(), port, 0));
        check(host != nullptr);
    }

    ~Connection() {
        disconnect();
        if (lease.empty() || borrowed) return;
        // Stopping the stream cancels /test, not the bounded release. A
        // lost release is harmless: the Host expires an idle reservation.
        stop = {};
        try {
            request(L"/api/v1/session/release", 4096, 500, "{}");
        } catch (...) {}
    }

    Json status();

    void reserve(const Json& status, bool requestShared = false, std::optional<int> slot = {},
                 const std::string& profile = {}, const std::string& runtime = {}, const std::string& weights = {}) {
        require(field(field(status, "audio_session"), "version") == 1, "Host session support required");
        if (!lease.empty()) return;
        const auto instance = label(field(status, "instance_id"));
        require(instance.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-") ==
                std::string::npos, "Invalid Host instance");
        auto headers = L"Content-Type: application/json\r\nX-VCC-Instance: " +
            std::wstring(instance.begin(),instance.end()) + L"\r\nX-VCC-Generation: " +
            std::to_wstring(field(field(status, "worker"), "generation").get<int>()) + L"\r\n";
        if (requestShared) {
            headers += L"X-VCC-Mode: shared-v1\r\n";
            if (!runtime.empty()) {
                require(validRuntime(runtime),"Invalid Hybrid runtime");
                headers+=L"X-VCC-Runtime: "+std::wstring(runtime.begin(),runtime.end())+L"\r\n";
            }
            if (!weights.empty()) {
                require(validWeights(weights),"Hybrid weights unavailable");
                headers+=L"X-VCC-Weights: "+std::wstring(weights.begin(),weights.end())+L"\r\n";
            }
            if (slot) headers += L"X-VCC-Slot: " + std::to_wstring(*slot) + L"\r\n";
            if (!profile.empty()) {
                require(hybridRoute(profile).has_value(),"Invalid Hybrid profile");
                headers+=L"X-VCC-Profile: "+std::wstring(profile.begin(),profile.end())+L"\r\n";
            }
        }
        // Even the current slot can queue behind another shared client's cold load.
        // Explicit profile loads use the Host's 300s model timeout. Allow for
        // IPC and the reply while retaining the normal 25ms cancellation poll.
        const int timeoutMs=!profile.empty() || !runtime.empty() || !weights.empty()?310000:requestShared?65000:3000;
        const auto reply = request(L"/api/v1/session/acquire", 4096, timeoutMs, "{}", headers.c_str());
        const auto token = label(field(reply, "token"));
        require(token.size() == 64 && token.find_first_not_of("0123456789abcdef") == std::string::npos,
            "Invalid Host session token");
        lease = token; // Release even if an older Host ignored the mode header.
        if (requestShared) {
            require(field(reply, "mode") == "shared-v1", "Host did not confirm shared-v1");
            shared = true;
        }
    }

    void checkStop() const {
        require(!stop || !stop(), "Cancelled");
    }

    void waitFor(Transfer& transfer, Clock::time_point deadline) const {
        for (;;) {
            checkStop();
            require(Clock::now() < deadline, "VCC response timed out");
            const auto result = WaitForSingleObject(transfer.event, 25);
            if (result == WAIT_TIMEOUT) continue;
            check(result == WAIT_OBJECT_0);
            checkStop();
            if (const DWORD code = transfer.error.load())
                throw std::runtime_error("WinHTTP error " + std::to_string(code));
            return;
        }
    }

    void disconnect() {
        // Closing the handle also abandons pending async I/O. Never wait for
        // a remote close handshake on reset, cancellation or shutdown.
        socket.reset();
        channel = nullptr;
        epoch.clear();
    }

    std::string exchange(std::string message, bool binary, int timeoutMs) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        const auto whole = binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        const auto fragment = binary ? WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
        const auto limit = binary ? headerBytes + maxFrames * 2 : 4096;
        const auto complete = [&](DWORD code) {
            if (code != NO_ERROR) throw std::runtime_error("WinHTTP error " + std::to_string(code));
            waitFor(*channel, deadline);
        };
        checkStop();
        channel->body = std::move(message);
        complete(WinHttpWebSocketSend(socket.get(), whole, channel->body.data(),
            static_cast<DWORD>(channel->body.size())));
        std::string response;
        for (;;) {
            complete(WinHttpWebSocketReceive(socket.get(), channel->chunk, sizeof(channel->chunk), nullptr, nullptr));
            const auto type = channel->type.load();
            require(type == fragment || type == whole, "VCC audio channel closed or invalid response");
            const auto bytes = channel->bytes.load();
            require(response.size() + bytes <= limit, "VCC response too large");
            response.append(channel->chunk, bytes);
            if (type == whole) return response;
        }
    }

    Json request(const wchar_t* path, std::size_t limit, int timeoutMs, std::string body = {},
                 const wchar_t* headers = L"Content-Type: application/json\r\n", bool upgrade = false) {
        Handle http{WinHttpOpenRequest(host.get(), body.empty() ? L"GET" : L"POST", path,
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure?WINHTTP_FLAG_SECURE:0), WinHttpCloseHandle};
        check(http != nullptr);
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        check(WinHttpSetOption(http.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) != FALSE);
        check(WinHttpSetTimeouts(http.get(), 1000, 1500, 3000, timeoutMs) != FALSE);
        if (upgrade) {
            require(!remote, "Local audio channel required");
            check(WinHttpSetOption(http.get(), WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) != FALSE);
        }
        auto pending = std::make_unique<Transfer>();
        check(pending->event != nullptr);
        pending->body = std::move(body);
        auto context = reinterpret_cast<DWORD_PTR>(pending.get());
        check(WinHttpSetOption(http.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) != FALSE);
        check(WinHttpSetStatusCallback(http.get(), Transfer::complete,
            WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0)
            != WINHTTP_INVALID_STATUS_CALLBACK);
        auto* transfer = pending.release();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        const auto wait = [&] { waitFor(*transfer, deadline); };
        const auto size = static_cast<DWORD>(transfer->body.size());
        checkStop();
        if (!authorization.empty())
            check(WinHttpAddRequestHeaders(http.get(),authorization.c_str(),static_cast<DWORD>(-1),WINHTTP_ADDREQ_FLAG_ADD));
        if (!lease.empty() && (size || shared)) {
            const auto header = L"X-VCC-Session: " + std::wstring(lease.begin(),lease.end()) + L"\r\n";
            check(WinHttpAddRequestHeaders(http.get(), header.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD));
        }
        check(WinHttpSendRequest(http.get(), headers, static_cast<DWORD>(-1),
            size ? transfer->body.data() : nullptr, size, size, context) != FALSE);
        wait();
        check(WinHttpReceiveResponse(http.get(), nullptr) != FALSE);
        wait();
        DWORD status = 0;
        DWORD length = sizeof(status);
        check(WinHttpQueryHeaders(http.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            nullptr, &status, &length, nullptr) != FALSE);
        if (upgrade) {
            require(status == 101, "VCC audio upgrade rejected");
            auto context = std::make_unique<Transfer>();
            check(context->event != nullptr);
            context->socket = true;
            socket.reset(WinHttpWebSocketCompleteUpgrade(http.get(), reinterpret_cast<DWORD_PTR>(context.get())));
            check(socket != nullptr);
            channel = context.release();
            return {};
        }
        std::string response;
        for (;;) {
            check(WinHttpReadData(http.get(), transfer->chunk, sizeof(transfer->chunk), nullptr) != FALSE);
            wait();
            const DWORD read = transfer->bytes.load();
            if (!read) break;
            require(response.size() + read <= limit, "VCC response too large");
            response.append(transfer->chunk, read);
        }
        auto json = Json::parse(response, [](int depth, Json::parse_event_t, Json&) {
            require(depth <= 64, "Invalid VCC JSON depth");
            return true;
        }, false);
        if (status != 200) {
            const auto code = label(field(field(json, "error"), "code"));
            throw std::runtime_error("VCC HTTP " + std::to_string(status) + " " + code);
        }
        require(json.is_object(), "Invalid VCC JSON");
        return json;
    }

    // Only fixed keys, bounded numbers and allowlisted ASCII detector and engine names
    // reach this form. The response omits the GET-only clientCapabilities.
    void setting(const char* key, const Json& value, const Inference* restoreQuality=nullptr, const std::string& weights={}) {
        const auto text = value.is_string() ? value.get<std::string>() : value.dump();
        const bool profile=std::string_view(key)=="hybridProfile";
        const bool runtime=std::string_view(key)=="hybridRuntime";
        const auto split=text.find(':');
        const auto last=text.rfind(':');
        const bool modelRuntime=std::string_view(key)=="modelSlotIndex" && split!=std::string::npos;
        const bool window=std::string_view(key)=="hybridWindow";
        require(weights.empty() || ((profile || runtime || window) && validWeights(weights)),"Hybrid weights unavailable");
        const auto result = request(L"/api/v1/session/update_settings", 4 * 1024 * 1024, profile || runtime || modelRuntime || window?310000:60000,
            std::string("key=") + key + "&val=" + text + (weights.empty()?"":"@"+weights),
            L"Content-Type: application/x-www-form-urlencoded\r\n");
        const bool selection = std::string_view(key) == "beatriceSelection";
        const auto& slot = field(result, "modelSlotIndex");
        const auto& pipeline = field(result, "pipelineInfo");
        const auto& inference=field(pipeline,"inference");
        const auto& preference=field(inference,"runtimePreference");
        require(weights.empty() || field(inference,"weights")==weights,"Hybrid weight readback failed");
        // Atomic slot + engine selection has no independent setting to echo.
        const bool confirmed = selection
            ? integer(slot, 0, 499) && std::to_string(slot.get<int>()) + ":" + label(field(pipeline, "backend")) == text
            : window ? preference==text.substr(0,split) && integer(field(result,"serverReadChunkSize"),1,375)
                    && integer(field(result,"extraConvertSize"),0,480000) && integer(field(result,"crossFadeOverlapSize"),0,48000)
                    && text.substr(text.find(':',split+1))==":"+field(result,"serverReadChunkSize").dump()
                        +":"+field(result,"extraConvertSize").dump()+":"+field(result,"crossFadeOverlapSize").dump()
            : runtime ? preference==text
            : modelRuntime ? integer(slot,0,499) && preference==text.substr(0,split)
                    && std::to_string(slot.get<int>())==text.substr(last+1)
                    && (restoreQuality ? field(pipeline,"profile")==restoreQuality->profile &&
                        field(inference,"autoQuality")==true && field(inference,"runtime")==restoreQuality->runtime
                        : last==split || field(pipeline,"profile")==text.substr(split+1,last-split-1))
            : profile && split!=std::string::npos ? preference==text.substr(0,split)
                    && field(pipeline,"profile")==text.substr(split+1)
            : profile ? field(pipeline,"profile")==text
            : field(result, key) == value;
        require(field(result, "status") == "OK" && field(result, "modelSlots").is_array()
                && confirmed, "VCC rejected setting; refresh before continuing");
        require(field(result, "backendError").is_null() || field(result, "backendError") == "",
            "VCC backend error; refresh before continuing");
    }

    Json models(const Json& payload, int timeoutMs = 15000) {
        require(!lease.empty(), "Model session required");
        const auto reply = request(L"/api/v1/session/models", 2 * modelChunk, timeoutMs, payload.dump());
        require(field(reply, "ok") == true, "Model operation failed; refresh before continuing");
        return reply;
    }

    void upload(int slot, const std::string& revision, const std::vector<Source>& sources,
                Json commit, const std::string& family = {}) {
        Json start{{"op", "begin"}, {"slot", slot}, {"files", Json::array()}};
        if (!family.empty()) start["family"] = family;
        if (!revision.empty()) start["revision"] = revision;
        for (const auto& source : sources) {
            const auto& p = source.part;
            start["files"].push_back({{"kind", p.kind}, {"name", p.name}, {"size", p.size}});
        }
        const auto id = label(field(models(start), "id"));
        require(!id.empty(), "Missing model upload id");
        try {
            std::vector<BYTE> buffer(modelChunk);
            for (const auto& source : sources) {
                const auto& p = source.part;
                std::uint64_t offset = 0;
                while (offset < p.size) {
                    checkStop();
                    const auto count = static_cast<DWORD>(std::min<std::uint64_t>(modelChunk, p.size - offset));
                    DWORD read = 0;
                    require(ReadFile(source.file.get(), buffer.data(), count, &read, nullptr) && read == count,
                        "Cannot read model input file");
                    const auto reply = models({{"op", "chunk"}, {"id", id}, {"kind", p.kind},
                        {"offset", offset}, {"data", encodeBytes(buffer.data(), read)}});
                    offset += read;
                    require(field(reply, "offset").is_number_unsigned() && field(reply, "offset") == offset,
                        "Wrong model upload offset");
                }
            }
            commit["op"] = "commit";
            commit["id"] = id;
            models(commit, commit.contains("precision") ? 300000 : 120000);
        } catch (...) {
            // The commit may already be durable. Only ask to discard pending data.
            auto cancelled = std::move(stop);
            stop = {};
            try { models({{"op", "abort"}, {"id", id}}, 1000); } catch (...) {}
            stop = std::move(cancelled);
            throw;
        }
    }

    void download(const ModelSlot& slot, const Part& part, HANDLE output, bool full) {
        std::vector<BYTE> buffer(modelChunk);
        std::uint64_t offset = 0;
        while (offset < part.size) {
            const auto reply = models({{"op", "read"}, {"slot", slot.slot}, {"revision", slot.revision},
                {"kind", part.kind}, {"offset", offset}, {"onlyModel", !full}});
            const auto& data = field(reply, "data");
            require(data.is_string(), "Missing model data");
            const auto& text = data.get_ref<const std::string&>();
            const auto count = static_cast<DWORD>(std::min<std::uint64_t>(modelChunk, part.size - offset));
            DWORD size = modelChunk;
            require(text.size() == ((count + 2) / 3) * 4
                    && CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), CRYPT_STRING_BASE64,
                        buffer.data(), &size, nullptr, nullptr)
                    && size == count && encodeBytes(buffer.data(), size) == text,
                "Invalid model chunk");
            DWORD written = 0;
            require(WriteFile(output, buffer.data(), size, &written, nullptr) && written == size,
                "Cannot write model file");
            offset += size;
        }
        require(FlushFileBuffers(output), "Cannot flush model file");
    }
};

BackendClient::BackendClient(unsigned short port, std::function<bool()> stop, const LanTarget& target)
    : connection_(std::make_unique<Connection>(port, std::move(stop),target)) {}
BackendClient::~BackendClient() = default;

ServerInfo BackendClient::probe() {
    return probeForWrite(false);
}

Preparation BackendClient::preparation(const std::string& instance,int generation) {
    // The Host knows what the Worker is doing even before /info is available.
    const auto host=connection_->request(L"/api/v1/status",65536,850);
    const auto& worker=field(host,"worker");
    if (field(host,"service_id")!="voice-changer-host" || field(host,"api_version")!=1 ||
        (!instance.empty() && (field(host,"instance_id")!=instance || field(worker,"generation")!=generation)))
        return {};
    const bool starting=field(worker,"state")=="starting";
    if (!starting && field(worker,"state")!="ready") return {};
    const auto& step=field(worker,"preparation");
    const auto phase=label(field(step,"phase")), stage=label(field(step,"stage"));
    Preparation result;
    for (auto name:{"runtime","load","stage","convert","cache","compile","transfer","warm","predict"})
        if (phase==name) result.phase=phase;
    if (result.phase.empty() && starting) result.phase="runtime";
    if (stage=="vec" || stage=="f0" || stage=="rvc") result.stage=stage;
    if (integer(field(step,"total"),1,3) && integer(field(step,"done"),0,field(step,"total").get<int>())) {
        result.done=field(step,"done").get<int>();
        result.total=field(step,"total").get<int>();
    }
    return result;
}

Json BackendClient::Connection::status() {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(4);
    Json host;
    for (;;) {
        const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
        require(remaining > 0, "Stale VCC telemetry");
        host = request(L"/api/v1/status", 65536, static_cast<int>(remaining));
        require(field(host, "service_id") == "voice-changer-host" && field(host, "api_version") == 1
                && !label(field(host, "instance_id")).empty(), "Incompatible VCC Host");
        const auto& worker = field(host, "worker");
        const auto state=label(field(worker,"state"));
        require(state!="failed" && state!="error" && state!="crashed","VCC Worker failed");
        require(state!="stopped" && state!="stopping" && state!="absent","VCC Worker stopped");
        require(state=="ready" && integer(field(worker, "generation"), 1),
            "VCC Worker not ready");
        // Long inference can temporarily prevent the Worker from publishing telemetry.
        if (field(worker, "telemetry_fresh") == true) break;
        require(field(worker, "telemetry_fresh") == false, "Unknown VCC telemetry state");
        checkStop();
        std::this_thread::sleep_until(std::min(deadline, steady_clock::now() + milliseconds(200)));
    }
    return host;
}

ServerLoad BackendClient::serverLoad(const std::string& instance,int generation) {
    const auto host=connection_->status();
    require(field(host,"instance_id")==instance && field(field(host,"worker"),"generation")==generation,
        "Host or Worker changed");
    return loadSnapshot(host);
}

bool BackendClient::predict(const ServerInfo& h,const std::string& profile,const std::string& runtime,const Tuning& w,
                            const std::string& weights) {
    const auto& target=profile.empty()?h.inference.profile:profile;
    // Secondary cards encode even standard CUDA presets as per-stage routes.
    const auto route=hybridRoute(target);
    if (!route) return false;
    const auto gpu=cudaIndex((*route)[0]);
    if (gpu<0 || gpu!=cudaIndex((*route)[1]) || gpu!=cudaIndex((*route)[2])) return false;
    auto canonical=*route;
    for (auto& stage:canonical) stage=std::string("g0")+stage.back();
    if (profileId(canonical).rfind("cuda-all",0)!=0) return false;
    if (!h.hybridPredict || !h.ready || !h.tuningAvailable || h.busy || h.shared || h.passthrough ||
        h.sharedActive.value_or(0) || connection_->remote || connection_->shared ||
        (runtime!="auto" && !(runtime=="rtx" && h.inference.cudaRuntimes==std::vector<std::string>{"rtx"})) ||
        h.inference.beatrice || h.backend!="hybrid" ||
        h.inference.selection(profile,false,runtime,findSlot(h,h.slot))!=Inference::Block::None ||
        !validChunk(h.backend,w.chunk,h.hybridWideWindows) ||
        !validHybridContext(w.extraFrames,w.crossfadeFrames,h.hybridLongContext,h.hybridWideWindows) ||
        h.instance.empty() || h.instance.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-")!=std::string::npos ||
        h.modelInstance.size()!=32 || h.modelInstance.find_first_not_of("0123456789abcdef")!=std::string::npos)
        return false;
    const auto& pair=weights.empty()?h.inference.defaultWeights:weights;
    if (!pair.empty() && !h.inference.offersWeights(pair)) return false;
    if (pair==h.inference.weights && target==h.inference.profile && runtime==h.inference.runtimePreference && w.chunk==h.tuning.chunk &&
        w.extraFrames==h.tuning.extraFrames && w.crossfadeFrames==h.tuning.crossfadeFrames) return false;
    const auto hint=std::to_string(h.slot)+":"+h.modelInstance+":"+target+":"+std::to_string(w.chunk)+":"+
        std::to_string(w.extraFrames)+":"+std::to_string(w.crossfadeFrames)+(pair.empty()?"":"@"+pair);
    const auto headers=L"Content-Type: application/json\r\nX-VCC-Instance: "+std::wstring(h.instance.begin(),h.instance.end())+
        L"\r\nX-VCC-Generation: "+std::to_wstring(h.generation)+L"\r\nX-VCC-Preset: "+std::wstring(hint.begin(),hint.end())+L"\r\n";
    return field(connection_->request(L"/api/v1/hybrid/predict",4096,1200,"{}",headers.c_str()),"accepted")==true;
}

ServerInfo BackendClient::selectProfile(const ServerInfo& expected,const std::string& profile,const std::string& runtime,
                                        const Tuning* window,const std::string& weights) {
    const auto preference=runtime.empty() && expected.inference.runtimeControls?std::string{"auto"}:runtime;
    const auto permitted=[&](const ServerInfo& h) {
        return h.inference.selection(profile,false,preference,findSlot(h,h.slot))==Inference::Block::None;
    };
    require(!connection_->shared && connection_->epoch.empty() && expected.backend=="hybrid"
        && permitted(expected),"shared_profile");
    const auto prior=probeForWrite(true);
    checkBaseline(expected,prior);
    checkSlot(expected,prior,prior.slot);
    require(prior.ready && permitted(prior),"shared_profile");
    const auto& target=profile.empty()?prior.inference.profile:profile;
    const auto& desired=weights.empty()?prior.inference.weights:weights;
    require(desired.empty() || prior.inference.offersWeights(desired),"Hybrid weights unavailable");
    auto planned=prior.tuning;
    if (window && prior.hybridWindow && prior.tuningAvailable && !prior.inference.beatrice &&
        prior.inference.runtimeControls && !connection_->remote) {
        planned.chunk=window->chunk;
        planned.extraFrames=window->extraFrames;
        planned.crossfadeFrames=window->crossfadeFrames;
        validateSettings(prior,checkSlot(expected,prior,prior.slot),planned);
    }
    const bool reshape=!sameTuning(prior.tuning,planned);
    // Reaffirm a compact choice on each new lease even if the last writer used it too.
    if (!reshape && desired==prior.inference.weights && (weights.empty() || weights==prior.inference.defaultWeights)
        && target==prior.inference.profile && preference==prior.inference.runtimePreference &&
        (profile.empty() || !prior.inference.autoQuality)) return prior;
    if (reshape) connection_->setting("hybridWindow",preference+":"+profile+":"+std::to_string(planned.chunk)
        +":"+std::to_string(planned.extraFrames)+":"+std::to_string(planned.crossfadeFrames),nullptr,desired);
    else if (profile.empty()) connection_->setting("hybridRuntime",preference,nullptr,desired);
    else connection_->setting("hybridProfile",preference.empty()?profile:preference+":"+profile,nullptr,desired);
    auto actual=readback(*this,prior,prior.slot);
    require(actual.inference.weights==desired,"Hybrid weight readback failed");
    require(actual.backend=="hybrid" && (profile.empty()?prior.inference.acceptsQuality(actual.inference):
        actual.inference.profile==target && !actual.inference.autoQuality)
        && actual.inference.runtimePreference==preference && permitted(actual)
        && (!reshape || (actual.tuningAvailable && sameTuning(actual.tuning,planned))),"Hybrid profile readback failed");
    return actual;
}

ServerInfo BackendClient::acquireShared(std::optional<int> slot, const ServerInfo* preview,
                                        const std::string& profile,const std::string& runtime,const std::string& weights) {
    auto& c = *connection_;
    require(c.lease.empty(), "Shared mode requires a new connection");
    require(!slot || (*slot >= 0 && *slot < 500), "Invalid shared slot");
    const auto host = c.status();
    const auto& session = field(host, "audio_session");
    const auto& model = field(host, "model");
    const auto& capacity = field(session, "shared_capacity");
    const auto& engines = field(host, "engines");
    require(integer(capacity, 1, 5) && integer(field(session, "shared_active"), 0, capacity.get<int>())
            && engines.is_array() && engines.size() == 1 && field(model, "ready") == true
            && integer(field(model, "slot"), 0, 499), "Shared mode unavailable on this Host");
    const auto& engine = field(engines.front(), "engine_id");
    const auto& backend = field(model, "backend");
    const auto device = label(field(model, "device"));
    const int current = field(model, "slot").get<int>();
    if ((engine=="vcc" && backend=="legacy") ||
        ((engine=="vcc" || engine=="rvc-official") && backend=="official")) {
        require(profile.empty() && runtime.empty() && weights.empty(),"shared_profile");
        require(!c.remote, "Shared RVC requires a local Host");
        require(device.size() > 5 && device.rfind("cuda:", 0) == 0
                && device.find_first_not_of("0123456789", 5) == std::string::npos,
            "Shared RVC requires CUDA");
        require(!slot || *slot == current, "Shared RVC requires the current slot");
    } else {
        require(engine == "rvc-hybrid" && backend == "hybrid"
                && hybridDevices(device),
            "Unsupported shared Hybrid device");
        require(device == "CPU" || !slot || *slot == current || field(session, "shared_switch") == true,
            "Shared Hybrid CUDA requires the current slot");
    }
    if (preview)
        require(preview->instance == field(host, "instance_id") && preview->backend == backend
                && preview->generation == field(field(host, "worker"), "generation"), "Host or Worker changed");
    // Without a capability preview the CLI omits an unspecified preference.
    // New Workers default to auto. Old and fixed-policy Workers need no header.
    require(weights.empty() || (validWeights(weights) && (!preview || preview->inference.offersWeights(weights))),
            "Hybrid weights unavailable");
    c.reserve(host, true, slot,profile,runtime,weights);
    // Session metrics and tuning may differ from the default model's.
    auto info = probe();
    require(info.instance == field(host, "instance_id")
            && info.generation == field(field(host, "worker"), "generation")
            && info.backend == backend && (!profile.empty() || info.device == device) && info.ready
            && info.slot == slot.value_or(current),
        "Shared model changed or unavailable");
    if (preview) checkSlot(*preview, info, info.slot);
    require(info.inference.weights==(weights.empty()?info.inference.defaultWeights:weights),"Hybrid weight readback failed");
    if (!runtime.empty() || info.inference.runtimeControls)
        require(info.inference.runtimeControls && info.inference.runtimePreference==(runtime.empty()?"auto":runtime)
            && info.inference.selection(info.inference.profile,true,runtime,findSlot(info,info.slot))==Inference::Block::None,
            "Hybrid runtime readback failed");
    require(profile.empty() || (info.inference.profile==profile
        && info.inference.blocked(profile,true)==Inference::Block::None),"Hybrid profile readback failed");
    if (info.device != "CPU" && info.backend=="hybrid" && info.slot != current)
        require(info.sharedSwitch, "Unsupported shared Hybrid profile");
    return info;
}

ServerInfo BackendClient::probeForWrite(bool reserve) {
    const auto host = connection_->status();
    if (reserve) connection_->reserve(host);
    const auto details = connection_->request(L"/info", 4 * 1024 * 1024, 4500);
    auto info = describe(host, details);
    // A retained shared selection previews its private profile. Following the
    // server on the next acquisition uses the root Worker's default instead.
    if (info.inference.runtimeControls && !connection_->shared)
        info.inference.defaultProfile=info.inference.profile;
    // A local status response can also describe a separate LAN listener.
    info.remoteHost = connection_->remote;
    const auto& session = field(host, "audio_session");
    info.binaryPcm = !connection_->remote && field(session, "binary_pcm") == true;
    const auto& capacity = field(session, "shared_capacity");
    const auto& active = field(session, "shared_active");
    if (integer(capacity, 0)) info.sharedCapacity = capacity.get<int>();
    if (integer(active, 0)) info.sharedActive = active.get<int>();
    info.sharedSwitch = info.backend == "hybrid" && field(session, "shared_switch") == true;
    info.sharedReason = label(field(session, "shared_reason"));
    if (connection_->shared) {
        info.shared = true;
        info.modelManagement = false;
        info.serverDevice.available = false;
        if (info.backend == "legacy" || info.backend == "official") {
            const auto* model = findSlot(info, info.slot);
            require(info.rvcBackend == info.backend && info.tuningAvailable && info.tuning.gpu >= 0
                    && info.tuning.f0Detector=="rmvpe"
                    && field(details,"inputSampleRate")==48000 && field(details,"outputSampleRate")==48000
                    && info.device == "cuda:" + std::to_string(info.tuning.gpu)
                    && model && !model->isONNX && model->descriptor.family == "RVC"
                    && model->descriptor.format == "pth" && extension(fs::u8path(model->modelFile)) == ".pth",
                "Shared RVC requires a CUDA PyTorch model, RMVPE and 48 kHz I/O");
            const auto& pipeline = field(details, "pipelineInfo");
            const auto& failures = field(pipeline, "inferenceFailureCount");
            const auto& hostFailures = field(field(details, "hostRuntimeInfo"), "failureCount");
            info.inferenceEpoch = label(field(pipeline, "inferenceMetricsEpoch"));
            require(!info.modelInstance.empty() && !info.inferenceEpoch.empty()
                    && integer(failures, 0) && integer(hostFailures, 0), "Shared RVC inference metrics unavailable");
            info.inferenceFailures = failures.get<int>();
            info.hostFailures = hostFailures.get<int>();
        } else {
            const auto& pipeline = field(details, "pipelineInfo");
            const auto& mode = field(pipeline, "parallelMode");
            info.sharedSwitch = info.sharedSwitch && field(pipeline, "sharedSwitch") == true && mode != "streams";
            info.switchState = label(field(pipeline, "switchState"));
            // A failed graph stops advertising shared capacity. Report the
            // inference failure before interpreting the empty profile list.
            require(field(details,"backendError")!="inference_failed","Hybrid inference failed");
            require(field(pipeline,"ready")==true,"VCC model not ready");
            const auto& plan=info.inference;
            if (plan.runtimeControls && plan.runtime!="mixed")
                require(plan.selection(plan.profile,true,plan.runtime,findSlot(info,info.slot))==Inference::Block::None,
                    "Hybrid runtime readback failed");
            require(info.backend == "hybrid" && (info.inference.policy.empty() ? (info.device == "CPU"
                    || (info.device == "CUDA+CPU" && field(pipeline, "profile") == "cuda-vec"
                        && (mode == "serial" || mode == "threads" || mode == "streams")))
                    : info.inference.blocked(info.inference.profile,true)==Inference::Block::None),
                "Unsupported shared Hybrid profile");
        }
    }
    // A writer sees its own reservation as busy. Never use it as a substitute
    // for Server Device ownership when checking a live reconfiguration.
    const auto& busy = field(session, "busy");
    if (busy.is_boolean()) info.sessionBusy = busy.get<bool>();
    const auto transport = label(field(session, "transport"));
    if (transport == "pcm-v1" || transport == "http") info.sessionTransport = transport;
    const auto& metrics = field(session, "metrics");
    for (auto key : {"server_processing_ms","worker_queue_ms","host_queue_ms","server_rtf","link_rtf",
                     "audio_roundtrip_ms","playback_queue_ms","monitor_queue_ms","input_dropped","blocks"}) {
        const auto& value = field(metrics, key);
        if (value.is_number() && value >= 0) info.sessionMetrics.emplace(key, value.get<double>());
    }
    if(connection_->remote) {
        info.modelManagement=false;
        if(!connection_->pairedLan || field(field(host,"lan"),"server_device_control")!=true)
            info.serverDevice.available=false;
    }
    connection_->observed = info;
    return info;
}

namespace {

void checkServerSnapshot(const ServerInfo& planned, const ServerInfo& now) {
    require(planned.instance == now.instance && planned.generation == now.generation, "Host or Worker changed");
    const auto& a = planned.serverDevice;
    const auto& b = now.serverDevice;
    require(a.available && b.available, "Server Device control unavailable");
    require(a.enabled == b.enabled && a.requested == b.requested && a.input == b.input && a.output == b.output
            && a.monitor == b.monitor && a.rate == b.rate && a.chunk == b.chunk
            && a.inputGain == b.inputGain && a.outputGain == b.outputGain && a.monitorGain == b.monitorGain,
        "Server Device configuration changed; refresh first");
    require(planned.modelInstance == now.modelInstance && planned.slot == now.slot
            && planned.backend == now.backend && planned.device == now.device
            && planned.tuningAvailable == now.tuningAvailable && sameTuning(planned.tuning, now.tuning),
        "Model configuration changed; refresh first");
    if (planned.slot >= 0 && findSlot(planned, planned.slot)) checkSlot(planned, now, planned.slot);
}

void checkServerSelection(const ServerDeviceInfo& before, const ServerDeviceInfo& now,
                          const ServerDeviceInfo& desired) {
    const auto endpoint = [](const auto& devices, int id) -> const std::string& {
        for (const auto& device : devices)
            if (id >= 0 && device.id == id) return device.name;
        throw std::runtime_error("Select an explicit, available Server Device");
    };
    require(endpoint(before.inputs, desired.input) == endpoint(now.inputs, desired.input)
            && endpoint(before.outputs, desired.output) == endpoint(now.outputs, desired.output)
            && (desired.monitor == -1 || endpoint(before.outputs, desired.monitor) == endpoint(now.outputs, desired.monitor)),
        "Server Device endpoint changed; refresh first");
}

void validateServerSettings(const ServerInfo& now, const ServerDeviceInfo& desired) {
    const int rate = desired.rate;
    require(rate == 48000 || (!isBeatriceBackend(now.backend)
            && (rate == 16000 || rate == 32000 || rate == 44100 || rate == 96000
                || (rate == 192000 && now.backend == "legacy"))), "Unsupported Server Device sample rate");
    const auto gain = [](double value) { return value >= 0 && value <= 10; };
    require(gain(desired.inputGain) && gain(desired.outputGain) && gain(desired.monitorGain),
        "Invalid Server Device gain");
    require(desired.chunk >= minimumChunk(now.backend) && desired.chunk <= 375, "Invalid Server Device block size");
    validateContext(now.tuning, now.backend == "legacy");
}

} // namespace

ServerInfo BackendClient::startServerDevice(const ServerInfo& expected, const ServerDeviceInfo& desired) {
    require(connection_->epoch.empty(), "Stop client audio before starting Server Device");
    auto planned = expected;
    auto& settings = planned.serverDevice;
    const auto verify = [&](const ServerInfo& now) {
        checkServerSnapshot(planned, now);
        require(expected.ready && now.ready && !now.passthrough, "Server Device requires a ready conversion model");
        const auto& d = now.serverDevice;
        checkServerSelection(expected.serverDevice, d, desired);
        if (!settings.requested)
            require(!d.hostBusy && !d.active && !d.ownsAudio && d.epoch == settings.epoch
                    && (d.state == "stopped" || d.state == "error"), "Server Device busy");
    };
    const auto current = probeForWrite(true);
    require(!settings.requested && !settings.active && !settings.ownsAudio, "Server Device busy");
    verify(current);
    validateServerSettings(current, desired);

    // Only the last write may open streams. Recheck the endpoints and model
    // after every edit. A failed POST is never retried or compensated blindly.
    const auto apply = [&](const char* key, auto member) {
        if (settings.*member == desired.*member) return;
        settings.*member = desired.*member;
        connection_->setting(key, settings.*member);
        verify(probe());
    };
    apply("serverInputDeviceId", &ServerDeviceInfo::input);
    apply("serverOutputDeviceId", &ServerDeviceInfo::output);
    apply("serverMonitorDeviceId", &ServerDeviceInfo::monitor);
    apply("serverAudioSampleRate", &ServerDeviceInfo::rate);
    apply("serverInputAudioGain", &ServerDeviceInfo::inputGain);
    apply("serverOutputAudioGain", &ServerDeviceInfo::outputGain);
    apply("serverMonitorAudioGain", &ServerDeviceInfo::monitorGain);
    planned.tuning.chunk = desired.chunk;
    apply("serverReadChunkSize", &ServerDeviceInfo::chunk);
    if (!settings.enabled) {
        settings.enabled = true;
        connection_->setting("enableServerAudio", 1);
        verify(probe());
    }
    settings.requested = true;
    connection_->setting("serverAudioStated", 1);
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(5);
    for (;;) {
        auto now = probe();
        const auto& d = now.serverDevice;
        if (!d.error.empty()) throw std::runtime_error("Server Device start failed: " + d.error);
        verify(now);
        if (d.state == "active" && d.active && d.ownsAudio && d.inputRate == desired.rate
                && d.outputRate == desired.rate) return now;
        require(steady_clock::now() < deadline,
            "Server Device start requested but not confirmed active; refresh or stop explicitly");
        std::this_thread::sleep_for(milliseconds(200));
    }
}

ServerInfo BackendClient::stopServerDevice(const ServerInfo& expected) {
    require(connection_->epoch.empty(), "Stop client audio before controlling Server Device");
    auto now = probeForWrite(true);
    auto planned = expected;
    auto& settings = planned.serverDevice;
    checkServerSnapshot(planned, now);
    require(settings.epoch == now.serverDevice.epoch, "Server Device session changed; refresh first");
    // An unplugged endpoint or a failed model must not prevent explicit stop.
    if (settings.requested) {
        settings.requested = false;
        connection_->setting("serverAudioStated", 0);
        now = probe();
        checkServerSnapshot(planned, now);
    }
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(5);
    while (now.serverDevice.active || now.serverDevice.ownsAudio || now.serverDevice.hostBusy) {
        require(steady_clock::now() < deadline, "Server Device stop not confirmed; refresh first");
        std::this_thread::sleep_for(milliseconds(200));
        now = probe();
        checkServerSnapshot(planned, now);
    }
    // Some Workers reset these automatically on stop. Repair only the rates
    // that still differ, while client PCM remains blocked by enableServerAudio.
    const auto restore = [&](const char* key, int value) {
        connection_->setting(key, value);
        now = probe();
        checkServerSnapshot(planned, now);
        require(!now.serverDevice.active && !now.serverDevice.ownsAudio && !now.serverDevice.hostBusy,
            "Server Device still busy");
    };
    if (settings.enabled) {
        if (now.serverDevice.inputRate && now.serverDevice.inputRate != 48000) restore("inputSampleRate", 48000);
        if (now.serverDevice.outputRate && now.serverDevice.outputRate != 48000) restore("outputSampleRate", 48000);
        settings.enabled = false;
        restore("enableServerAudio", 0);
    }
    require(!now.busy, "Server Device still busy");
    return now;
}

ServerInfo BackendClient::modelPreflight(const ServerInfo& expected, int slot, bool vacant) {
    require(connection_->epoch.empty(), "Stop audio before managing models");
    const auto info = probeForWrite(true);
    checkBaseline(expected, info);
    require(expected.modelManagement && info.modelManagement, "Host model management unavailable");
    if (vacant) {
        checkVacant(expected, slot);
        checkVacant(info, slot);
    } else {
        const auto& entry = checkSlot(expected, info, slot);
        require(info.backend != "hybrid" || entry.supportsBackend("hybrid"), "hybrid_incompatible");
        const auto& revision = entry.revision;
        require(revision.size() == 64 && revision.find_first_not_of("0123456789abcdef") == std::string::npos,
            "Invalid model revision");
    }
    return info;
}

ServerInfo BackendClient::importModel(const ServerInfo& expected, int slot, const fs::path& model,
        const fs::path& index, const std::string& name, const std::string& description, const fs::path& icon) {
    const auto title = modelName(name.empty() ? model.stem().u8string() : name, description);
    std::vector<Source> sources;
    sources.emplace_back("model", model);
    if (!index.empty()) sources.emplace_back("index", index);
    if (!icon.empty()) sources.emplace_back("icon", icon);
    const auto prior = modelPreflight(expected, slot, true);
    const auto format = extension(model).substr(1);
    const bool convert = prior.backend == "hybrid" && format == "pth";
    require(prior.backend != "hybrid" || format == "onnx" || format == "zip" || (convert && prior.catalog->canImport("pth")),
        "hybrid_incompatible");
    require(icon.empty() || prior.catalog->coverUpload, "invalid_icon");
    require(expected.catalog->canImport(format) && prior.catalog->canImport(format), "unsupported_model");
    require(format != "zip" || index.empty(), "unsupported_model");
    connection_->upload(slot, {}, sources, {{"name", title}, {"description", description}},
        format == "zip" ? "BeatriceV2" : "");
    auto now = probe();
    checkWriter(expected, now);
    const auto* item = findSlot(now, slot);
    auto installed = model.filename();
    const bool oldExport = convert && item && item->isONNX;
    if (oldExport) installed.replace_extension(".hybrid.onnx");
    require(item && item->modelFile == installed.u8string() && item->indexFile == index.filename().u8string()
            && item->iconFile == icon.filename().u8string() && item->name == title
            && item->description == description && !item->revision.empty()
            && item->descriptor.format == (oldExport ? "onnx" : format), "Model import readback failed");
    return now;
}

ServerInfo BackendClient::changeEmbedder(const ServerInfo& expected, const std::string& key) {
    auto prior=modelPreflight(expected,expected.slot);
    const auto& old=*findSlot(prior,expected.slot);
    require(prior.ready && (prior.backend=="legacy" || prior.backend=="hybrid") && old.canOverride && !old.beatrice() &&
            (key.empty() || std::find(old.embedders.begin(),old.embedders.end(),key)!=old.embedders.end()),
            "embedder_incompatible");
    connection_->models({{"op","embedder"},{"slot",prior.slot},{"revision",old.revision},
                         {"override_embedder",key.empty()?Json(nullptr):Json(key)}},120000);
    auto now=probe();
    checkWriter(expected,now);
    auto* item=findSlot(now,expected.slot);
    require(item && now.slot==expected.slot && now.ready && now.backend==prior.backend && item->modelFile==old.modelFile &&
            item->overrideEmbedder==key && item->activeOverride==key, "Embedder readback failed");
    return now;
}

ServerInfo BackendClient::editModel(const ServerInfo& expected, int slot, const std::string& name,
        const std::string& description, const fs::path& icon, bool removeIcon) {
    require(icon.empty() || !removeIcon, "Conflicting model cover edit");
    const auto title = modelName(name, description);
    const auto prior = modelPreflight(expected, slot);
    const auto& old = *findSlot(prior, slot);
    require(old.metadataEditable, "Unsupported existing metadata");
    if (!icon.empty()) {
        require(prior.catalog->coverUpload, "invalid_icon");
        std::vector<Source> sources;
        sources.emplace_back("icon", icon);
        connection_->upload(slot, old.revision, sources, {{"name", title}, {"description", description}});
    } else {
        connection_->models({{"op", "edit"}, {"slot", slot}, {"revision", old.revision},
            {"name", title}, {"description", description}, {"removeIcon", removeIcon}});
    }
    auto now = probe();
    checkWriter(expected, now);
    const auto* item = findSlot(now, slot);
    require(item && item->name == title && item->description == description
            && item->modelFile == old.modelFile && item->indexFile == old.indexFile && !item->revision.empty()
            && (removeIcon ? item->iconFile.empty() : icon.empty() ? item->iconFile == old.iconFile
                : !item->iconFile.empty() && item->iconFile != old.iconFile), "Model edit readback failed");
    return now;
}

ServerInfo BackendClient::moveModel(const ServerInfo& expected, int slot, int target) {
    const auto prior = modelPreflight(expected, slot);
    require(slot != prior.slot, "Cannot move active model");
    checkVacant(expected, target);
    checkVacant(prior, target);
    const auto& old = *findSlot(prior, slot);
    connection_->models({{"op", "move"}, {"slot", slot}, {"target", target}, {"revision", old.revision}});
    auto now = probe();
    checkWriter(expected, now);
    checkVacant(now, slot);
    const auto* item = findSlot(now, target);
    require(item && item->name == old.name && item->description == old.description
            && item->modelFile == old.modelFile && item->indexFile == old.indexFile
            && item->iconFile == old.iconFile && !item->revision.empty(), "Model move readback failed");
    return now;
}

ServerInfo BackendClient::convertModel(const ServerInfo& expected, int slot, int target,
                                       const std::string& precision, const fs::path& calibration) {
    const auto prior = modelPreflight(expected, slot);
    const auto& source = *findSlot(prior, slot);
    require(prior.catalog->canImport("onnx") && expected.catalog->canImport("onnx")
            && source.canConvert(precision, prior.backendFor(source)), "unsupported_model");
    checkVacant(expected, target);
    checkVacant(prior, target);
    if (precision == "int8") {
        require(!calibration.empty(), "invalid_calibration");
        std::vector<Source> inputs;
        inputs.emplace_back("calibration", calibration);
        connection_->upload(slot, source.revision, inputs, {{"target", target}, {"precision", precision}}, "RVC");
    } else {
        require(calibration.empty(), "Unexpected calibration file");
        connection_->models({{"op", "convert"}, {"slot", slot}, {"target", target},
            {"precision", precision}, {"revision", source.revision}}, 300000);
    }
    auto now = probe();
    checkBaseline(prior, now);
    checkSlot(prior, now, slot);
    const auto* item = findSlot(now, target);
    require(item && item->isONNX && item->descriptor.format == "onnx"
            && item->descriptor.precision == precision && item->supportsBackend("legacy")
            && extension(fs::u8path(item->modelFile)) == ".onnx"
            && item->indexFile == source.indexFile && item->iconFile == source.iconFile
            && !item->revision.empty(), "Model conversion readback failed");
    return now;
}

ServerInfo BackendClient::deleteModel(const ServerInfo& expected, int slot) {
    const auto prior = modelPreflight(expected, slot);
    require(slot != prior.slot, "Cannot delete active model");
    connection_->models({{"op", "delete"}, {"slot", slot}, {"revision", findSlot(prior, slot)->revision}});
    auto now = probe();
    checkWriter(expected, now);
    checkVacant(now, slot);
    return now;
}

void BackendClient::saveModel(const ServerInfo& expected, int slot, const fs::path& path, bool full) {
    checkLeaf(path.filename().u8string());
    require(!fs::exists(path), "Select a new destination");
    const auto prior = modelPreflight(expected, slot);
    const auto& model = *findSlot(prior, slot);
    require(full || extension(path) == extension(fs::u8path(model.modelFile)), "Wrong model file extension");
    const auto parts = manifest(model, connection_->models({{"op", "export"}, {"slot", slot},
        {"revision", model.revision}, {"onlyModel", !full}}), full);
    Staging stage(path);
    for (const auto& part : parts) {
        if (!full && part.kind != "model") continue;
        auto file = stage.create(part.name);
        connection_->download(model, part, file.get(), full);
    }
    modelPreflight(prior, slot);
    connection_->checkStop();
    stage.publish(path, full);
}

void BackendClient::downloadModel(const ServerInfo& expected, int slot, const fs::path& newFile) {
    saveModel(expected, slot, newFile, false);
}

void BackendClient::exportModel(const ServerInfo& expected, int slot, const fs::path& newFolder) {
    saveModel(expected, slot, newFolder, true);
}

ServerInfo BackendClient::selectModel(const ServerInfo& expected, int slot, const std::string& engine,
                                      const std::string& runtime,const std::string& profile) {
    require(!connection_->shared || (expected.sharedSwitch && engine.empty()), "shared_slot_unavailable");
    require(connection_->epoch.empty(), "Stop audio before changing model");
    const auto prior = probeForWrite(true);
    checkBaseline(expected, prior);
    require(!connection_->shared || prior.sharedSwitch, "shared_slot_unavailable");
    const auto& target = checkSlot(expected, prior, slot);
    require(engine.empty() || (prior.backend != "hybrid" && target.beatrice() && isBeatriceBackend(engine)), "unsupported_model");
    const auto backend = engine.empty() ? prior.backendFor(target) : engine;
    if (backend == "official" && target.isONNX)
        require(target.supportsBackend(backend), "This Official worker requires a PyTorch model");
    require(target.supportsBackend(backend), "unsupported_model");
    // A previous RVC slot may have pinned a different runtime. Apply the new
    // choice together with the slot so a failed load leaves both untouched.
    const bool atomic=!connection_->shared && prior.inference.runtimeControls && !target.beatrice();
    const auto preference=atomic?(runtime.empty()?std::string{"auto"}:runtime):prior.inference.runtimePreference;
    if (atomic) {
        require(validRuntime(preference) && ((profile.empty() && prior.inference.profile.empty()) ||
            prior.inference.selection(profile,false,preference,&target)==Inference::Block::None),"shared_profile");
    } else require(runtime.empty() && profile.empty(),"Invalid Hybrid runtime or profile");
    const auto profileMatches=[&](const Inference& result) {
        return profile.empty()?prior.inference.acceptsQuality(result):result.profile==profile && !result.autoQuality;
    };
    if (prior.slot == slot && prior.ready && prior.backend == backend &&
        preference==prior.inference.runtimePreference && profileMatches(prior.inference)) return prior;
    if (target.beatrice() && isBeatriceBackend(prior.beatricePreference)) {
        connection_->setting("beatriceSelection", std::to_string(slot) + ":" + backend);
    } else if (atomic) {
        connection_->setting("modelSlotIndex",preference+":"+(profile.empty()?"":profile+":")+std::to_string(slot));
    } else {
        require(backend != "beatrice-open", "unsupported_model");
        connection_->setting("modelSlotIndex", slot);
    }
    auto now = readback(*this, prior, slot);
    require((!target.beatrice() && backend != "hybrid") || now.backend == backend, "Model backend readback failed");
    require(backend!="hybrid" || now.inference.beatrice!=prior.inference.beatrice ||
        (profileMatches(now.inference) && now.inference.runtimePreference==preference),
        "Hybrid profile readback failed");
    return now;
}

std::future<ServerInfo> BackendClient::switchProfile(const std::string& target, std::function<bool()> stop,
                                                     std::function<void(Preparation)> progress,
                                                     std::optional<Tuning> window, int voice, std::string weights) {
    const auto& c=*connection_;
    const auto& h=c.observed;
    require(!c.remote && !c.epoch.empty() && !c.lease.empty() && h.canSwitchLive(target,window,voice,weights),
        "Invalid live profile");
    return std::async(std::launch::async,[port=c.port,lease=c.lease,shared=c.shared,epoch=c.epoch,
            previous=h.inference.profile,prior=h.tuning,target,window,voice,weights=std::move(weights),resize=window && window->chunk!=h.tuning.chunk,
            stop=std::move(stop),progress=std::move(progress)] {
        BackendClient observer(port,stop);
        auto& side=*observer.connection_;
        side.borrowed=true;
        side.lease=lease;
        side.shared=shared;
        std::random_device random;
        std::string id;
        for (int i=0;i<32;++i) id+="0123456789abcdef"[random()&15];
        Json request{{"stream_epoch",epoch},{"profile",target},{"request_id",id}};
        if (voice>=0) request["slot"]=voice;
        if (!weights.empty()) request["weights"]=weights;
        if (window) request["window"]={{"chunk",window->chunk},{"extra",window->extraFrames},{"fade",window->crossfadeFrames}};
        const auto body=request.dump();
        const auto deadline=Connection::Clock::now()+std::chrono::seconds(310);
        // The Host identifies repeated polls by ID. Never start a second
        // operation when the first acknowledgement was lost.
        int retries=0;
        for (;;) {
            Json reply;
            try {
                reply=side.request(L"/api/v1/session/live_profile",4096,4000,body);
                retries=0;
            } catch (const std::exception& error) {
                if (++retries>2 || std::string_view(error.what()).find("WinHTTP")!=0) throw;
                side.checkStop();
                continue;
            }
            const auto state=label(field(reply,"state"));
            const auto& active=state=="ok"?target:previous;
            require(field(reply,"request_id")==id && field(reply,"profile")==target &&
                    field(reply,"activeProfile")==active && (!window || field(reply,"window")==request["window"]) &&
                    (voice<0 || field(reply,"slot")==voice) && (weights.empty() || field(reply,"weights")==weights),
                    "Unexpected live profile reply");
            if (state=="ok" || state=="failed") {
                auto actual=observer.probe();
                // The worker publishes the new slot on commit. The Host
                // refreshes its model telemetry independently. Poll reads on
                // the observer only, without delaying the audio transport.
                const auto until=Connection::Clock::now()+std::chrono::seconds(4);
                while (state=="ok" && voice>=0 && actual.slot==voice && !actual.ready &&
                       Connection::Clock::now()<until) {
                    side.checkStop();
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    actual=observer.probe();
                }
                require(actual.inference.profile==active &&
                        (voice>=0 || !window || sameTuning(actual.tuning,state=="ok"?*window:prior)),
                        "Live profile not confirmed");
                return actual;
            }
            require((state=="preparing" || state=="ready") && Connection::Clock::now()<deadline,
                    "Live profile not confirmed");
            Preparation step;
            step.phase=state=="ready"?(resize?"resize":"switch"):label(field(reply,"stage"));
            if (integer(field(reply,"total"),1,100) && integer(field(reply,"done"),0,field(reply,"total").get<int>())) {
                step.total=field(reply,"total").get<int>();
                step.done=field(reply,"done").get<int>();
            }
            progress(std::move(step));
            // For a new packet length the callback returns as soon as the
            // audio worker has sent the first block. Confirm without a poll delay.
            if (resize && state=="ready") continue;
            for (int i=0;i<8;++i) {
                side.checkStop();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }
    });
}

ServerInfo BackendClient::confirmProfile(const std::string& target, const ServerInfo* result,
                                         const std::optional<Tuning>& window, int voice, const std::string& weights) {
    auto expected=connection_->observed;
    // A backlog reset can race the boundary where the server adopts a tier.
    // No conversion is in flight here. Check which tier survived before begin().
    auto actual=result?*result:probe();
    auto planned=window.value_or(expected.tuning);
    if (voice>=0) {
        planned.speaker=0;
        planned.indexRatio=0.;
        planned.protect=.5;
    }
    if (actual.inference.profile==target && actual.slot==(voice<0?expected.slot:voice) &&
        (weights.empty() || actual.inference.weights==weights) && sameTuning(actual.tuning,planned)) {
        if (expected.inference.profile!=target) expected.inference.autoQuality=false;
        expected.inference.profile=target;
        if (!weights.empty()) expected.inference.weights=weights;
        if (voice>=0) expected.slot=voice;
        expected.tuning=planned;
        if (window) expected.blockFrames=window->chunk*128u;
    }
    checkBaseline(expected,actual);
    checkSlot(expected,actual,expected.slot);
    require(actual.ready && actual.shared==expected.shared && actual.blockFrames==expected.blockFrames &&
            actual.inference.tensorRtx==expected.inference.tensorRtx,"Live profile readback failed");
    connection_->observed=actual;
    return actual;
}

ServerInfo BackendClient::confirmSharedSwitch(const ServerInfo& previous, const ServerInfo& candidate) {
    auto actual = probe();
    require(actual.shared && actual.ready && (actual.switchState == "ok" || actual.switchState == "failed"),
        "shared_switch_unconfirmed");
    const auto& expected = actual.switchState == "ok" ? candidate : previous;
    checkBaseline(expected, actual);
    require(actual.blockFrames == expected.blockFrames, "shared_switch_unconfirmed");
    checkSlot(expected, actual, actual.slot);
    return actual;
}

ServerInfo BackendClient::applySettings(const ServerInfo& expected, const Tuning& desired) {
    require(connection_->epoch.empty(), "Stop audio before changing settings");
    auto current = probeForWrite(true);
    checkBaseline(expected, current);
    require(current.ready && current.tuningAvailable, "Model settings unavailable");
    if (connection_->shared) {
        auto permitted = current.tuning;
        permitted.tran = desired.tran;
        permitted.indexRatio = desired.indexRatio;
        if (current.backend != "official") permitted.protect = desired.protect;
        if (current.backend == "hybrid") {
            permitted.speaker = desired.speaker;
            permitted.rmsMixRate = desired.rmsMixRate;
            permitted.volumeMode = desired.volumeMode;
            permitted.indexScope = desired.indexScope;
            permitted.rmvpeThreshold = desired.rmvpeThreshold;
            if (current.hybridContext) permitted.crossfadeFrames = desired.crossfadeFrames;
        }
        require(sameTuning(desired, permitted), "Unsupported shared tuning change");
    }
    require(!connection_->remote || current.shared || desired.rmsMixRate == current.tuning.rmsMixRate,
        "RMS mix unavailable on remote Host");
    validateSettings(current, checkSlot(expected, current, current.slot), desired);
    if (current.hybridWindow && current.inference.runtimeControls && !current.inference.beatrice &&
        !connection_->shared && !connection_->remote && current.tuning.chunk!=desired.chunk &&
        current.tuning.extraFrames!=desired.extraFrames)
        current=selectProfile(current,{},current.inference.runtimePreference,&desired);

    // A verified hybridWindow rebuild starts a new metrics epoch. Check the
    // remaining preset writes against that instance, including during rollback.
    auto planned = current.tuning;
    const auto apply = [&](const char* key, auto member) {
        if (planned.*member == desired.*member) return;
        planned.*member = desired.*member;
        connection_->setting(key, planned.*member);
        current = readback(*this, current, current.slot, &planned);
    };
    if (!validChunk(current.backend, planned.chunk, current.hybridWideWindows))
        apply("serverReadChunkSize",&Tuning::chunk);
    apply("gpu", &Tuning::gpu);
    apply("f0Detector", &Tuning::f0Detector);
    apply("tran", &Tuning::tran);
    apply("dstId", &Tuning::speaker);
    apply("indexScope", &Tuning::indexScope);
    apply("indexRatio", &Tuning::indexRatio);
    apply("protect", &Tuning::protect);
    apply("volumeMode", &Tuning::volumeMode);
    apply("rmvpeThreshold", &Tuning::rmvpeThreshold);
    apply("rmsMixRate", &Tuning::rmsMixRate);
    apply("extraConvertSize", &Tuning::extraFrames);
    apply("crossFadeOverlapSize", &Tuning::crossfadeFrames);
    apply("serverReadChunkSize", &Tuning::chunk);
    return current;
}

ServerInfo BackendClient::reservePrevious(const ServerInfo& expected) {
    auto actual=probeForWrite(true);
    checkBaseline(expected,actual);
    checkSlot(expected,actual,expected.slot);
    require(actual.ready,"Previous model not ready");
    return actual;
}

void BackendClient::pauseAudio() {
    require(!connection_->lease.empty(), "No active VCC session");
    connection_->disconnect();
}

ServerInfo BackendClient::restoreAudio(const ServerInfo& verified,int attemptedSlot,const std::string& attemptedProfile) {
    pauseAudio();
    // A failed POST can have taken effect. Read the actual Worker before
    // compensating, and never write to another instance or a replaced slot.
    auto current = probe();
    checkWriter(verified, current);
    // A pinned model switch can reach the Worker before its response is lost.
    // Only compensate the exact attempted slot and profile on the same lease.
    const bool restoreProfile=!current.shared && current.inference.runtimeControls &&
        current.slot==attemptedSlot && !attemptedProfile.empty() &&
        (current.slot!=verified.slot || !current.inference.sameExecution(verified.inference)) &&
        current.inference.profile==attemptedProfile && !current.inference.autoQuality;
    require(restoreProfile || verified.inference.acceptsQuality(current.inference),"Hybrid profile readback failed");
    checkSlot(verified, current, verified.slot);
    if (restoreProfile) checkSlot(verified,current,attemptedSlot);
    if (restoreProfile && verified.inference.autoQuality) {
        // The rejected model may not advertise the old decoder's E tier.
        // Re-evaluate the old slot, then verify both its policy and actual tier.
        const auto& plan=verified.inference;
        require((plan.profile=="cuda-all" || plan.profile=="cuda-all-e") && validRuntime(plan.runtimePreference),
            "Invalid automatic Hybrid profile");
        connection_->setting("modelSlotIndex",plan.runtimePreference+":recommended:"+std::to_string(verified.slot),&plan);
        current=readback(*this,verified,verified.slot);
    } else if (restoreProfile || !current.ready || current.slot != verified.slot || current.backend != verified.backend) {
        current = selectModel(current, verified.slot,
            isBeatriceBackend(verified.backend) ? verified.backend : std::string{},
            current.inference.runtimeControls && !current.shared?verified.inference.runtimePreference:std::string{},
            restoreProfile?verified.inference.profile:std::string{});
    }
    require(current.backend == verified.backend && current.slot == verified.slot &&
            current.inference.sameExecution(verified.inference),
        "Previous model backend unavailable");
    if (!sameTuning(current.tuning, verified.tuning))
        current = applySettings(current, verified.tuning);
    require(current.ready && current.device == verified.device && current.blockFrames == verified.blockFrames
            && current.inference.sameExecution(verified.inference)
            && current.tuningAvailable == verified.tuningAvailable && sameTuning(current.tuning, verified.tuning),
        "Previous model settings unavailable");
    return current;
}

void BackendClient::begin() {
    auto& c = *connection_;
    c.disconnect();
    const auto prior = c.observed;
    const auto info = probeForWrite(true);
    require(!info.busy, "Server Device enabled or busy");
    require(!info.passthrough, "VCC passThrough enabled");
    // A different client can persist shorter or longer chunks. Allow the
    // settings page to repair those values, but never start an invalid stream.
    require(info.blockFrames <= 48000 && info.blockFrames >= 1024, "Invalid VCC block size");
    require(validChunk(info.backend, info.tuning.chunk, info.hybridWideWindows),
        info.backend == "legacy" ? "Legacy requires at least 4096 frames per block" : "Invalid VCC block size");
    require(info.ready, "VCC model not ready");
    validateContext(info.tuning, info.backend == "legacy");
    // The caller may already have sized its audio buffers from an earlier probe.
    require(prior.instance.empty() || (info.instance == prior.instance && info.generation == prior.generation
            && info.slot == prior.slot && info.backend == prior.backend && info.device == prior.device
            && info.inference.sameExecution(prior.inference)
            && info.modelInstance == prior.modelInstance && info.tuningAvailable == prior.tuningAvailable
            && info.blockFrames == prior.blockFrames && sameTuning(info.tuning, prior.tuning)),
        "Host, Worker or model configuration changed");
    if (!prior.instance.empty()) checkSlot(prior,info,info.slot);
    wchar_t transport[5]{};
    const bool forceHttp = GetEnvironmentVariableW(L"VCC_AUDIO_TRANSPORT", transport, 5) == 4
        && _wcsicmp(transport, L"http") == 0;
    const bool binary = info.binaryPcm && !forceHttp;
    const auto reset = c.request(L"/api/v1/session/reset_audio", 4096, 60000, "{}",
        binary ? L"Content-Type: application/json\r\nX-VCC-Transport: pcm-v1\r\n" : L"Content-Type: application/json\r\n");
    const auto epoch = label(field(reset, "stream_epoch"));
    require(!epoch.empty() && epoch.size() <= 64, "Invalid audio epoch");
    if (binary) {
        const auto& revision = field(reset, "config_revision");
        require(epoch.size() == 32 && epoch.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos
                && revision.is_number_unsigned() && revision > 0 && revision <= UINT32_MAX,
                "Invalid PCM stream configuration");
        c.revision = revision.get<std::uint32_t>();
        try {
            c.request(L"/api/v1/audio", 0, 3000, {}, L"", true);
            const Json hello{{"token",c.lease},{"stream_epoch",epoch},{"config_revision",c.revision}};
            const auto ack = Json::parse(c.exchange(hello.dump(), false, 3000), nullptr, false);
            require(field(ack, "ready") == true, "VCC audio channel not ready");
        } catch (...) {
            c.disconnect();
            throw;
        }
    }
    c.epoch = epoch;
    c.sequence = binary ? 1 : 0;
    c.variable = info.backend == "official";
}

bool BackendClient::binaryAudio() const {
    return connection_->socket != nullptr;
}

std::vector<float> BackendClient::convert(const float* mono, std::size_t frames,
                                           PlaybackMetrics playback, ServerMetrics* server) {
    auto& c = *connection_;
    require(!c.epoch.empty(), "No active VCC session");
    const auto input = quantize(mono, frames);
    if (server) *server = {};
    // Never replay a block when the server may already have consumed it.
    try {
        if (c.socket) {
            auto reply = c.exchange(pcmPacket(c.epoch, c.revision, c.sequence, input, playback),
                true, c.sequence == 1 ? 60000 : 10000);
            auto output = pcmResponse(c.channel->body, reply, frames, c.variable, server);
            ++c.sequence;
            return output;
        }
        const auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        Json audio{{"timestamp", timestamp}, {"stream_epoch", c.epoch},
            {"sequence", c.sequence}, {"buffer", encode(input)}};
        const auto reply = c.request(L"/api/v1/session/test", maxEncoded + 4096, c.sequence ? 10000 : 60000, audio.dump());
        const auto& stamp = field(reply, "timestamp");
        const auto& seq = field(reply, "sequence");
        require(stamp.is_number_integer() && stamp == timestamp && seq.is_number_integer()
                && seq == c.sequence && field(reply, "stream_epoch") == c.epoch,
            "Stale VCC audio response");
        const auto& changed = field(reply, "changedVoiceBase64");
        auto output = decodeOutput(changed, frames, c.variable);
        if (server && c.observed.backend=="hybrid") {
            server->processing=static_cast<float>(measurement(reply,"processing_ms"));
            server->workerQueue=static_cast<float>(measurement(reply,"worker_queue_ms"));
            server->rtf=static_cast<float>(measurement(reply,"server_rtf"));
        }
        require(changed != field(audio, "buffer") || std::all_of(output.begin(), output.end(),
            [](float sample) { return sample == 0; }), "Unchanged PCM: possible passThrough");
        ++c.sequence;
        return output;
    } catch (...) {
        c.disconnect();
        throw;
    }
}

} // namespace vc
