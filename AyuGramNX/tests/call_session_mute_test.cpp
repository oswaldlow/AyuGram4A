#include <cassert>
#include <iostream>
#include <vector>

#include "tg3ds/calls/known_dh_prime.hpp"
#include "tg3ds/calls/session.hpp"
#include "tg3ds/mtproto/tl.hpp"

// Exercise the production CallSession with a controlled worker boundary.
// Holding worker completion creates the real retiring-worker window without
// relying on host scheduling or making DH deliberately slow in the product.
namespace tg3ds::calls {
namespace {
struct WorkerRecord {
    bool stopped = false, finished = false, muted = false;
    bool generated = false, muted_at_generate = false;
};
std::vector<WorkerRecord> records;
}
struct CallWorker::Impl { std::size_t index = 0; };
CallWorker::CallWorker(bool) : impl_(std::make_unique<Impl>()) {
    impl_->index = records.size();
    records.emplace_back();
}
CallWorker::~CallWorker() = default;
bool CallWorker::running() const { return !records[impl_->index].stopped; }
bool CallWorker::generate(DhConfig) {
    auto& record = records[impl_->index];
    record.generated = true;
    record.muted_at_generate = record.muted;
    return true;
}
bool CallWorker::finish(Bytes, const Bytes&, bool, std::int64_t) { return true; }
bool CallWorker::start_media(std::vector<RelayEndpoint>) { return true; }
bool CallWorker::receive_signaling(Bytes) { return true; }
bool CallWorker::pop_event(WorkerEvent&) { return false; }
WorkerStatus CallWorker::status() const { return {}; }
void CallWorker::mute(bool value) { records[impl_->index].muted = value; }
void CallWorker::stop() { records[impl_->index].stopped = true; }
bool CallWorker::done() const { return records[impl_->index].finished; }
}

using namespace tg3ds::calls;
Bytes dh_config() {
    tg3ds::mtproto::TlWriter writer;
    writer.put_u32(0x2c221edd);
    writer.put_i32(3);
    writer.put_bytes(Bytes(kTelegramDhPrime.begin(), kTelegramDhPrime.end()));
    writer.put_i32(1);
    writer.put_bytes(Bytes(256, 55));
    return writer.take();
}
void retry_mute(bool leave_muted) {
    records.clear();
    std::int64_t sent = 0;
    CallSession session([&](const Bytes&, std::int64_t& id) { id = ++sent; return true; });
    assert(session.dial(11, 22, 123, "Bob", 1000));
    session.hangup(1001);
    session.close();
    assert(session.dial(11, 22, 123, "Bob", 1002));
    assert(records.size() == 1 && records[0].stopped);
    assert(session.view().detail == "Finishing previous call…");
    session.toggle_mute();
    if (!leave_muted) session.toggle_mute();
    assert(session.view().muted == leave_muted);
    records[0].finished = true;
    session.pump(1003);
    assert(records.size() == 2 && records[1].muted == leave_muted);
    // The state must reach the new worker before the first queued DH command,
    // not be repaired later when media/audio have already started.
    assert(session.rpc_result(sent, dh_config(), {}, 1004));
    assert(records[1].generated && records[1].muted_at_generate == leave_muted);
    session.toggle_mute();
    assert(session.view().muted == !leave_muted && records[1].muted == !leave_muted);
}
int main() {
    retry_mute(true);
    retry_mute(false);
    std::cout << "CALL SESSION MUTE PASS: mute/unmute retained across delayed worker creation, "
                 "applied before DH, subsequent toggles delivered\n";
}
