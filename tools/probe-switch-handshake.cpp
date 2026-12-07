// Sporegram — first end-to-end proof on Horizon.
//
// Performs the unencrypted MTProto authorization-key exchange against a
// Telegram data centre and prints the outcome to the console. That single
// exchange puts the whole ported stack under load at once: bsd:u sockets, the
// abridged transport, mbedtls bignum arithmetic for RSA and Diffie-Hellman, and
// libnx's CSPRNG.
//
// It touches no account. create_auth_key is step one of MTProto and precedes
// any notion of a user, so running this adds no device to anybody's Telegram
// and needs no api_id. The key it produces is discarded when the probe exits.
//
// Companion to the host probes in this directory, which need an authenticated
// session.tgs and therefore cannot be the first thing a new platform runs.

#include <switch.h>

#include <cinttypes>
#include <cstdio>
#include <string>

#include "tg3ds/client_config.hpp"
#include "tg3ds/mtproto/auth.hpp"
#include "tg3ds/platform/network.hpp"

namespace {

void wait_for_exit() {
    std::printf("\n\x1b[90mPress + to exit.\x1b[0m\n");
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) {
            break;
        }
        consoleUpdate(nullptr);
    }
}

}  // namespace

int main(int, char**) {
    consoleInit(nullptr);

    // ASCII only. libnx's built-in console draws from a single-byte bitmap
    // font, so a UTF-8 em dash arrives as three separate garbage glyphs — as
    // it did on the first hardware run. This constraint is the console's
    // alone; the real UI renders through freetype and has no such limit.
    std::printf("\x1b[35mSporegram\x1b[0m - MTProto handshake probe\n");
    std::printf("\x1b[90m%s environment, DC%d\x1b[0m\n\n",
                tg3ds::client_config::kUseTestEnvironment ? "test" : "production",
                static_cast<int>(tg3ds::client_config::kDefaultDcId));
    consoleUpdate(nullptr);

    tg3ds::platform::NetworkRuntime network;
    std::string error;

    std::printf("Opening bsd:u ... ");
    consoleUpdate(nullptr);
    if (!network.initialize(error)) {
        std::printf("\x1b[31mfailed\x1b[0m\n  %s\n", error.c_str());
        wait_for_exit();
        consoleExit(nullptr);
        return EXIT_FAILURE;
    }
    std::printf("\x1b[32mok\x1b[0m\n");

    std::printf("Exchanging authorization key ... ");
    consoleUpdate(nullptr);

    tg3ds::mtproto::AuthKey auth_key{};
    std::int64_t time_offset = 0;
    std::int64_t server_salt = 0;

    const bool ok = tg3ds::mtproto::create_auth_key(
        tg3ds::client_config::kDefaultDcAddress,
        tg3ds::client_config::kDefaultPort,
        tg3ds::client_config::kDefaultDcId,
        auth_key, time_offset, server_salt, error);

    if (!ok) {
        std::printf("\x1b[31mfailed\x1b[0m\n  %s\n", error.c_str());
        wait_for_exit();
        consoleExit(nullptr);
        return EXIT_FAILURE;
    }

    // A short fingerprint, not the key. The key is ephemeral and thrown away
    // here, but printing one to a screen is still a bad habit to establish.
    std::printf("\x1b[32mok\x1b[0m\n\n");
    std::printf("  key fingerprint  %02x%02x%02x%02x\n",
                auth_key[0], auth_key[1], auth_key[2], auth_key[3]);
    std::printf("  server salt      %016" PRIx64 "\n",
                static_cast<std::uint64_t>(server_salt));
    std::printf("  clock offset     %" PRId64 " s\n", time_offset);
    std::printf("\n\x1b[32mThe port reached Telegram and completed the exchange.\x1b[0m\n");

    wait_for_exit();
    consoleExit(nullptr);
    return EXIT_SUCCESS;
}
