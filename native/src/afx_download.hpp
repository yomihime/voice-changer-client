#pragma once
#include "afx.hpp"
#include <atomic>
#include <filesystem>
#include <thread>

namespace vc {
enum class AfxStage {
    Idle, Downloading, Verifying, Cancelling, Opening, Opened, Cancelled,
    NetworkError, StorageError, Untrusted, OpenError
};

// One user-initiated transfer per window. The worker never reads mutable UI state.
class AfxDownload {
public:
    using Launch = bool (*)(const std::filesystem::path&);
    ~AfxDownload() { shutdown(); }
    void start(AfxDevice device, void (*notify)());
    void cancel();
    void shutdown();
    AfxStage stage() const { return stage_.load(); }
    int percent() const { return percent_.load(); }
private:
    friend struct AfxDownloadTest;
    std::atomic<AfxStage> stage_{AfxStage::Idle};
    std::atomic<int> percent_{0};
    std::thread thread_;
    void run(const AfxDevice&,const std::filesystem::path&,Launch,void (*)());
    void verifyAndOpen(const std::filesystem::path&,Launch);
};
}
