// Build against the unmodified pinned tgcalls CryptoHelper.cpp, not a
// translation of its formula. scripts/test-calls-upstream.sh fetches it.
#include <cassert>
#include <iostream>

#include "CryptoHelper.h"
#include "tg3ds/calls/crypto.hpp"
using namespace tg3ds::calls;
int main() {
    Key key{};
    for (unsigned i = 0; i < key.size(); ++i) key[i] = i;
    for (bool signaling : {false, true})
        for (bool caller : {false, true}) {
            PacketCipher local(key, caller, signaling), receiver(key, !caller, signaling);
            const int x = (caller ? 0 : 8) + (signaling ? 128 : 0);
            for (unsigned size : {5, 16, 31, 128, 1436, 16368}) {
                Bytes plain(size), expected(size + 16), actual, opened;
                for (unsigned i = 0; i < size; ++i) plain[i] = i * 17 + size;
                auto digest =
                    tgcalls::ConcatSHA256(tgcalls::MemorySpan{key.data() + 88 + x, 32},
                                          tgcalls::MemorySpan{plain.data(), plain.size()});
                std::copy_n(digest.data() + 8, 16, expected.data());
                tgcalls::AesProcessCtr({plain.data(), plain.size()}, expected.data() + 16,
                                       tgcalls::PrepareAesKeyIv(key.data(), expected.data(), x));
                assert(local.seal(plain, actual) && actual == expected);
                assert(receiver.open(expected, opened) && opened == plain);
            }
        }
    std::cout << "CALL UPSTREAM CRYPTO PASS: unmodified Telegram CryptoHelper, all "
                 "directions/channels/sizes\n";
}
