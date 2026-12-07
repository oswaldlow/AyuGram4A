#pragma once
#include <string>

#include "tg3ds/calls/crypto.hpp"

namespace tg3ds::calls {
// Run on the call worker, never on the UI thread. No secrets are persisted.
class DhExchange {
   public:
    ~DhExchange();
    DhExchange() = default;
    DhExchange(const DhExchange&) = delete;
    DhExchange& operator=(const DhExchange&) = delete;
    bool generate(int generator, const Bytes& prime, const Bytes& server_random,
                  std::string& error);
    const Bytes& public_value() const { return public_; }
    mtproto::Sha256Digest commitment() const;
    bool finish(const Bytes& peer_public, Key& key, std::int64_t& fingerprint,
                std::string& error) const;

   private:
    Key exponent_{};
    Bytes prime_, public_;
};
bool call_fingerprint(const Key& key, std::int64_t& fingerprint);
bool call_verification(const Key& key, const Bytes& caller_public, mtproto::Sha256Digest& result);
}  // namespace tg3ds::calls
