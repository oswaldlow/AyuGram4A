#pragma once
// Native production worker / DH and retry test. Simulated Telegram replies;
// no network connection, microphone, account or external call.
#include <3ds.h>

#include <cstdio>
#include <deque>

#include "call_test_gzip.hpp"
#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/calls/session.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/platform/network.hpp"
namespace tg3ds::ui {
inline void native_call_lifecycle() {
    using namespace calls;
    const auto now = [] { return std::uint64_t(platform::monotonic_time_microseconds() / 1000); };
    const auto config = [] {
        mtproto::TlWriter w;
        w.put_u32(0x2c221edd);
        w.put_i32(3);
        w.put_bytes(Bytes(kTelegramDhPrime.begin(), kTelegramDhPrime.end()));
        w.put_i32(1);
        w.put_bytes(Bytes(256, 55));
        return call_test_gzip(w.take());
    };
    const auto ps = psInit();
    bool passed = false;
    unsigned attempts = 0;
    std::uint64_t maximum = 0;
    std::string detail;
    if (R_SUCCEEDED(ps)) {
        std::deque<Bytes> sent;
        CallSession session([&](const Bytes& body, std::int64_t& id) {
            sent.push_back(body);
            id = sent.size();
            return true;
        });
        passed = true;
        for (unsigned i = 0; i < 3 && passed; ++i) {
            const auto began = now();
            if (!session.dial(11, i == 1 ? 33 : 22, 123, "Offline native fixture", began)) {
                detail = "dial rejected";
                passed = false;
                break;
            }
            std::size_t processed = sent.size() > 0 ? sent.size() - 1 : 0;
            // All requests remain in-memory fixtures; never sent to Telegram.
            while (now() - began < 30000 && session.view().phase == CallPhase::Preparing) {
                while (processed < sent.size()) {
                    const auto request = ++processed;
                    mtproto::TlReader r(sent[request - 1]);
                    std::uint32_t ctor = 0;
                    if (r.get_u32(ctor) && ctor == 0x26cf8950)
                        session.rpc_result(request, config(), {}, now());
                }
                session.pump(now());
                svcSleepThread(2000000);
            }
            maximum = std::max(maximum, now() - began);
            if (session.view().phase != CallPhase::Dialing) {
                detail = session.view().detail;
                passed = false;
                break;
            }
            mtproto::TlReader r(sent.back());
            std::uint32_t ctor = 0;
            if (!r.get_u32(ctor) || ctor != 0x42ff96ed) {
                detail = "no request";
                passed = false;
                break;
            }
            if (i == 1) {
                session.rpc_result(sent.size(), {}, "USER_PRIVACY_RESTRICTED", now());
                if (session.view().phase != CallPhase::Failed) {
                    detail = "failure not surfaced";
                    passed = false;
                    break;
                }
            } else {
                mtproto::TlWriter w;
                w.put_u32(0xec82e140);
                w.put_u32(0xc5226f17);
                w.put_u32(0);
                w.put_i64(77 + i);
                w.put_i64(99);
                w.put_i32(0);
                w.put_i64(11);
                w.put_i64(22);
                w.put_u32(0xfc878fc8);
                w.put_u32(2);
                w.put_i32(65);
                w.put_i32(92);
                w.put_u32(0x1cb5c415);
                w.put_i32(1);
                w.put_string("2.7.7");
                w.put_u32(0x1cb5c415);
                w.put_i32(2);
                for (auto id : {11, 22}) {
                    w.put_u32(0xd3bc4b7a);
                    w.put_i64(id);
                }
                if (!session.rpc_result(sent.size(), call_test_gzip(w.take()), {}, now()) ||
                    session.view().phase != CallPhase::Dialing) {
                    detail = "compressed request response failed";
                    passed = false;
                    break;
                }
                session.hangup(now());
                if (session.view().phase != CallPhase::Ended) {
                    detail = "hangup failed";
                    passed = false;
                    break;
                }
            }
            session.close();
            ++attempts;
        }
    } else
        detail = "psInit failed";
    // Destroy the worker before closing its random service.
    if (R_SUCCEEDED(ps)) psExit();
    if (FILE* f = std::fopen("sdmc:/3ds/telegram-3ds/qa-call-lifecycle.tsv", "w")) {
        std::fprintf(
            f, "pass\tattempts\tmax_prepare_ms\tps_result\tdetail\n%u\t%u\t%llu\t%08lx\t%s\n",
            passed, attempts, (unsigned long long)maximum, (unsigned long)ps, detail.c_str());
        std::fclose(f);
    }
}
}  // namespace tg3ds::ui
