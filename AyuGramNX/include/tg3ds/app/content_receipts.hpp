#pragma once
#include "tg3ds/mtproto/api.hpp"
#include <string>
#include <vector>

namespace tg3ds::app {
struct ContentReceipt {
    mtproto::ApiInputPeer peer;
    std::int32_t message = 0;
};
constexpr std::size_t kMaxContentReceipts = 256;
bool load_content_receipts(const std::string& path, std::int64_t account,
                           std::vector<ContentReceipt>& records);
bool save_content_receipts(const std::string& path, std::int64_t account,
                           const std::vector<ContentReceipt>& records);
}
