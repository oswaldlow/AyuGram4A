#include <algorithm>
#include <cstdlib>

#include "tg3ds/calls/rtcp.hpp"
namespace tg3ds::calls {
namespace {
std::uint32_t read(const std::uint8_t* p, unsigned n) {
    std::uint32_t v = 0;
    while (n--) v = (v << 8) | *p++;
    return v;
}
void put(Bytes& b, std::uint32_t v, unsigned n) {
    while (n--) b.push_back(static_cast<std::uint8_t>(v >> (n * 8)));
}
int distance(std::uint16_t a, std::uint16_t b) {
    const auto d = std::uint16_t(a - b);
    return d >= 32768 ? int(d) - 65536 : int(d);
}
void finish(Bytes& b) {
    while (b.size() % 4) b.push_back(0);
    const auto n = b.size() / 4 - 1;
    b[2] = n >> 8;
    b[3] = n;
}
}  // namespace
void CallRtcp::received_rtp(const Bytes& b, std::uint64_t now) {
    if (b.size() < 12 || (b[0] >> 6) != 2 || (b[1] & 127) != 111 ||
        read(b.data() + 8, 4) != remote_)
        return;
    const auto seq = static_cast<std::uint16_t>(read(b.data() + 2, 2));
    bool unique = true;
    if (!have_rtp_) {
        base_ = highest_ = seq;
        seen_ = 1;
        have_rtp_ = true;
    } else {
        const auto d = distance(seq, static_cast<std::uint16_t>(highest_));
        if (d > 0) {
            highest_ += d;
            seen_ = d >= 64 ? 1 : (seen_ << d) | 1;
        } else if (d <= -64)
            unique = false;
        else {
            const auto bit = std::uint64_t(1) << -d;
            unique = (seen_ & bit) == 0;
            seen_ |= bit;
        }
    }
    if (unique) {
        ++received_;
        const auto transit = static_cast<std::int64_t>(now * 48) - read(b.data() + 4, 4);
        if (received_ > 1) {
            // Signed 32-bit RTP difference, including timestamp wrap.
            auto d = static_cast<std::uint32_t>(transit - transit_);
            const auto signed_d =
                d >= 0x80000000U ? static_cast<std::int64_t>(d) - 0x100000000LL : d;
            jitter16_ += std::llabs(signed_d) - ((jitter16_ + 8) >> 4);
        }
        transit_ = transit;
    }
    std::size_t at = 12 + 4 * (b[0] & 15);
    if (!(b[0] & 16) || at + 4 > b.size() || read(b.data() + at, 2) != 0xbede) return;
    const auto end = at + 4 + 4 * read(b.data() + at + 2, 2);
    if (end > b.size()) return;
    at += 4;
    while (at < end) {
        const auto h = b[at++];
        if (!h) continue;
        if ((h >> 4) == 15) break;
        const auto size = unsigned(h & 15) + 1;
        if (size > end - at) return;
        if ((h >> 4) == 1 && size == 2) {
            const auto transport = static_cast<std::uint16_t>(read(b.data() + at, 2));
            if (!have_twcc_) {
                have_twcc_ = true;
                twcc_base_ = transport;
            }
            int offset = distance(transport, twcc_base_);
            if (offset < 0) return;
            if (offset >= int(arrivals_.size())) {
                // A prolonged outage cannot grow feedback memory or produce
                // a giant packet. Rebase; the next report shows the new range.
                arrivals_.fill(0);
                arrival_count_ = 0;
                twcc_base_ = transport;
                offset = 0;
            }
            if (!arrivals_[offset]) arrivals_[offset] = now * 1000 + 1;
            arrival_count_ = std::max(arrival_count_, unsigned(offset + 1));
            return;
        }
        at += size;
    }
}
bool CallRtcp::received_control(const Bytes& b, std::uint64_t now) {
    if (b.empty() || b.size() > 1452) return false;
    std::uint32_t sr = last_sr_;
    bool found = false;
    for (std::size_t at = 0; at < b.size();) {
        if (b.size() - at < 4 || (b[at] >> 6) != 2) return false;
        const auto n = 4 * (read(b.data() + at + 2, 2) + 1);
        if (n < 4 || n > b.size() - at) return false;
        std::size_t effective = n;
        if (b[at] & 32) {
            if (at + n != b.size() || !b.back() || b.back() > n - 4) return false;
            effective -= b.back();
        }
        const unsigned count = b[at] & 31;
        if (b[at + 1] == 200) {
            if (effective < 28 + 24 * count) return false;
            if (read(b.data() + at + 4, 4) == remote_) {
                sr = read(b.data() + at + 10, 4);
                found = true;
            }
        } else if (b[at + 1] == 201 && effective < 8 + 24 * count)
            return false;
        else if ((b[at + 1] == 205 || b[at + 1] == 206) && effective < 12)
            return false;
        at += n;
    }
    if (found) {
        last_sr_ = sr;
        sr_at_ = now;
    }
    return true;
}
bool CallRtcp::feedback(std::uint64_t now, Bytes& out) {
    out.clear();
    if (have_rtp_ && (!last_report_ || now - last_report_ >= 1000)) {
        last_report_ = std::max<std::uint64_t>(1, now);
        const auto expected = highest_ - base_ + 1, interval = expected - previous_expected_;
        const auto received_interval = received_ - previous_received_;
        const auto lost_interval = interval > received_interval ? interval - received_interval : 0;
        const auto lost =
            expected > received_ ? std::min<std::uint32_t>(expected - received_, 0x7fffff) : 0;
        out = {0x81, 201, 0, 7};
        put(out, local_, 4);
        put(out, remote_, 4);
        put(out,
            interval ? std::min<std::uint32_t>(255, (std::uint64_t(lost_interval) * 256) / interval)
                     : 0,
            1);
        put(out, lost, 3);
        put(out, highest_, 4);
        put(out, std::max<std::int64_t>(0, jitter16_) >> 4, 4);
        put(out, last_sr_, 4);
        put(out, last_sr_ ? std::min<std::uint64_t>(UINT32_MAX, (now - sr_at_) * 65536 / 1000) : 0,
            4);
        previous_expected_ = expected;
        previous_received_ = received_;
        // Compound RR + CNAME, no user/account information.
        out.insert(out.end(), {0x81, 202, 0, 3});
        put(out, local_, 4);
        out.insert(out.end(), {1, 5, 't', 'g', '3', 'd', 's', 0});
        return true;
    }
    if (!arrival_count_ || (last_feedback_ && now - last_feedback_ < 100)) return false;
    last_feedback_ = std::max<std::uint64_t>(1, now);
    unsigned first = 0;
    while (first < arrival_count_ && !arrivals_[first]) ++first;
    if (first == arrival_count_) return false;
    const auto reference = (arrivals_[first] - 1) / 64000;
    std::int64_t previous = reference * 64000;
    std::array<unsigned, 128> status{};
    Bytes deltas;
    unsigned count = 0;
    for (; count < arrival_count_; ++count)
        if (arrivals_[count]) {
            const auto time = static_cast<std::int64_t>(arrivals_[count] - 1);
            const auto delta = (time - previous + (time >= previous ? 125 : -125)) / 250;
            if (delta < INT16_MIN || delta > INT16_MAX) break;
            status[count] = delta >= 0 && delta <= 255 ? 1 : 2;
            put(deltas, static_cast<std::uint32_t>(delta), status[count]);
            previous += delta * 250;
        }
    if (!count) return false;
    out = {0x8f, 205, 0, 0};
    put(out, local_, 4);
    put(out, 0, 4);
    put(out, twcc_base_, 2);
    put(out, count, 2);
    put(out, reference & 0xffffff, 3);
    out.push_back(feedback_count_++);
    for (unsigned i = 0; i < count; i += 7) {
        unsigned chunk = 0xc000;
        for (unsigned j = 0; j < 7 && i + j < count; ++j) chunk |= status[i + j] << (12 - 2 * j);
        put(out, chunk, 2);
    }
    out.insert(out.end(), deltas.begin(), deltas.end());
    finish(out);
    for (unsigned i = count; i < arrival_count_; ++i) arrivals_[i - count] = arrivals_[i];
    arrival_count_ -= count;
    std::fill(arrivals_.begin() + arrival_count_, arrivals_.end(), 0);
    twcc_base_ = static_cast<std::uint16_t>(twcc_base_ + count);
    return true;
}
}  // namespace tg3ds::calls
