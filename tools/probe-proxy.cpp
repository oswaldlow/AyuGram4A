// Host probe for the proxy transport.
//
//   probe-proxy --unit
//       Offline checks: link parsing / formatting round trips, secret
//       decoding, config file save/load.
//   probe-proxy [link-or-"direct"] [dc-address] [dc-port] [dc-id]
//       Runs the real unencrypted MTProto auth-key exchange (create_auth_key,
//       the same call tools/probe-switch-handshake.cpp makes) through the
//       given proxy. Touches no account; the key is discarded.

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "tg3ds/client_config.hpp"
#include "tg3ds/mtproto/auth.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/proxy.hpp"

using tg3ds::platform::ProxyConfig;
using tg3ds::platform::ProxyType;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& what) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL %s\n", what.c_str());
    } else {
        std::printf("ok   %s\n", what.c_str());
    }
}

bool same(const ProxyConfig& a, const ProxyConfig& b) {
    return a.type == b.type && a.host == b.host && a.port == b.port &&
           a.username == b.username && a.password == b.password && a.secret == b.secret;
}

void expect_parse(const std::string& link, ProxyType type, const std::string& host,
                  std::uint16_t port, const std::string& user, const std::string& pass,
                  const std::string& secret) {
    ProxyConfig config;
    std::string error;
    const bool parsed = tg3ds::platform::parse_proxy_link(link, config, error);
    check(parsed, "parse " + link + (parsed ? "" : " (" + error + ")"));
    if (!parsed) return;
    check(config.type == type && config.host == host && config.port == port &&
              config.username == user && config.password == pass && config.secret == secret,
          "fields of " + link + " -> " + tg3ds::platform::proxy_summary(config) +
              " user=" + config.username + " pass=" + config.password +
              " secret=" + config.secret);
    const std::string back = tg3ds::platform::proxy_to_link(config);
    ProxyConfig again;
    check(tg3ds::platform::parse_proxy_link(back, again, error) && same(config, again),
          "roundtrip " + back);
}

void expect_reject(const std::string& link) {
    ProxyConfig config;
    std::string error;
    const bool parsed = tg3ds::platform::parse_proxy_link(link, config, error);
    check(!parsed && !error.empty(), "reject " + link + " (" + error + ")");
}

int run_unit() {
    const std::string plain = "0123456789abcdef0123456789abcdef";
    expect_parse("tg://proxy?server=proxy.example.com&port=443&secret=" + plain,
                 ProxyType::MtProto, "proxy.example.com", 443, "", "", plain);
    expect_parse("https://t.me/proxy?server=1.2.3.4&port=8443&secret=DD" +
                     std::string("0123456789ABCDEF0123456789ABCDEF"),
                 ProxyType::MtProto, "1.2.3.4", 8443, "", "", "dd" + plain);
    // ee + key + hex("www.google.com")
    const std::string ee = "ee" + plain + "7777772e676f6f676c652e636f6d";
    expect_parse("t.me/proxy?server=a.b&port=1&secret=" + ee, ProxyType::MtProto, "a.b", 1,
                 "", "", ee);
    // The same ee secret in base64url, as Telegram itself shares them.
    expect_parse("tg://proxy?server=a.b&port=1&secret=7gEjRWeJq83vASNFZ4mrze93d3cuZ29vZ2xlLmNvbQ",
                 ProxyType::MtProto, "a.b", 1, "", "", ee);
    expect_parse("tg://proxy?server=a.b&port=1&secret=7gEjRWeJq83vASNFZ4mrze93d3cuZ29vZ2xlLmNvbQ%3D%3D",
                 ProxyType::MtProto, "a.b", 1, "", "", ee);
    expect_parse("tg://socks?server=10.0.0.1&port=1080", ProxyType::Socks5, "10.0.0.1", 1080,
                 "", "", "");
    expect_parse("tg://socks?server=10.0.0.1&port=1080&user=al%20ice&pass=p%40ss%26w",
                 ProxyType::Socks5, "10.0.0.1", 1080, "al ice", "p@ss&w", "");
    expect_parse("https://t.me/socks?server=h.example&port=9050&user=u&pass=p",
                 ProxyType::Socks5, "h.example", 9050, "u", "p", "");
    expect_parse("socks5://user:pa%3Ass@127.0.0.1:1080", ProxyType::Socks5, "127.0.0.1",
                 1080, "user", "pa:ss", "");
    expect_parse("socks5://127.0.0.1:1081/", ProxyType::Socks5, "127.0.0.1", 1081, "", "", "");
    expect_parse("http://bob:secret@proxy.local:3128", ProxyType::Http, "proxy.local", 3128,
                 "bob", "secret", "");
    expect_parse("http://proxy.local:8080", ProxyType::Http, "proxy.local", 8080, "", "", "");
    expect_parse("  TG://PROXY?SERVER=x.y&PORT=443&SECRET=" + plain + "  ", ProxyType::MtProto,
                 "x.y", 443, "", "", plain);
    expect_reject("");
    expect_reject("tg://proxy?server=a&port=443");
    expect_reject("tg://proxy?server=a&port=0&secret=" + plain);
    expect_reject("tg://proxy?server=a&port=443&secret=abcd");
    expect_reject("tg://proxy?server=a&port=443&secret=ff" + plain);
    expect_reject("tg://resolve?domain=durov");
    expect_reject("ftp://a:21");
    expect_reject("socks5://a:99999");

    ProxyConfig none;
    check(!none.enabled() && tg3ds::platform::proxy_summary(none) == "Direct connection",
          "summary of none");
    ProxyConfig mt;
    std::string error;
    tg3ds::platform::parse_proxy_link("tg://proxy?server=h&port=443&secret=" + ee, mt, error);
    check(tg3ds::platform::proxy_summary(mt) == "MTProto TLS \xC2\xB7 h:443",
          "summary " + tg3ds::platform::proxy_summary(mt));

    const std::string path = "/tmp/sporegram-proxy-unit.txt";
    for (const ProxyConfig& config :
         {mt, ProxyConfig{ProxyType::Socks5, "1.2.3.4", 1080, "u s", "p=w", ""},
          ProxyConfig{ProxyType::Http, "h", 80, "", "", ""}, none}) {
        ProxyConfig loaded;
        check(tg3ds::platform::save_proxy_file(path, config) &&
                  tg3ds::platform::load_proxy_file(path, loaded) && same(loaded, config),
              "file roundtrip " + tg3ds::platform::proxy_summary(config));
    }
    {
        std::FILE* file = std::fopen(path.c_str(), "wb");
        std::fputs("\xEF\xBB\xBF# hand written\r\n  Type = MTProto \r\nserver= q.example\r\n"
                   "port=443\r\nsecret = 7gEjRWeJq83vASNFZ4mrze93d3cuZ29vZ2xlLmNvbQ\r\n"
                   "garbage line\r\n", file);
        std::fclose(file);
        ProxyConfig loaded;
        check(tg3ds::platform::load_proxy_file(path, loaded) &&
                  loaded.type == ProxyType::MtProto && loaded.host == "q.example" &&
                  loaded.port == 443 && loaded.secret == ee,
              "tolerant load");
        file = std::fopen(path.c_str(), "wb");
        std::fputs("socks5://a:b@10.1.1.1:1080\n", file);
        std::fclose(file);
        check(tg3ds::platform::load_proxy_file(path, loaded) &&
                  loaded.type == ProxyType::Socks5 && loaded.username == "a",
              "bare link file");
    }
    check(!tg3ds::platform::load_proxy_file("/nonexistent/x", none), "missing file");

    tg3ds::platform::set_proxy(mt);
    check(same(tg3ds::platform::current_proxy(), mt), "set/current");
    tg3ds::platform::set_proxy(ProxyConfig{});

    std::printf("%s: %d failure(s)\n", g_failures == 0 ? "UNIT PASS" : "UNIT FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--unit") == 0) return run_unit();

    const std::string link = argc > 1 ? argv[1] : "direct";
    const std::string address = argc > 2 ? argv[2] : tg3ds::client_config::kDefaultDcAddress;
    const auto port = static_cast<std::uint16_t>(
        argc > 3 ? std::atoi(argv[3]) : tg3ds::client_config::kDefaultPort);
    const std::int32_t dc_id = argc > 4 ? std::atoi(argv[4]) : tg3ds::client_config::kDefaultDcId;

    ProxyConfig config;
    if (link != "direct") {
        std::string error;
        if (!tg3ds::platform::parse_proxy_link(link, config, error)) {
            std::printf("bad proxy link: %s\n", error.c_str());
            return 2;
        }
    }
    tg3ds::platform::set_proxy(config);

    tg3ds::platform::NetworkRuntime network;
    std::string error;
    if (!network.initialize(error)) {
        std::printf("network init failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("route: %s -> DC%d %s:%u\n",
                tg3ds::platform::proxy_summary(config).c_str(), static_cast<int>(dc_id),
                address.c_str(), static_cast<unsigned>(port));
    std::fflush(stdout);

    tg3ds::mtproto::AuthKey auth_key{};
    std::int64_t time_offset = 0;
    std::int64_t server_salt = 0;
    const std::int64_t started = tg3ds::platform::monotonic_time_microseconds();
    const bool ok = tg3ds::mtproto::create_auth_key(address, port, dc_id, auth_key, time_offset,
                                                    server_salt, error);
    const std::int64_t elapsed_ms =
        (tg3ds::platform::monotonic_time_microseconds() - started) / 1000;
    if (!ok) {
        std::printf("AUTH FAIL after %" PRId64 " ms: %s\n", elapsed_ms, error.c_str());
        return 1;
    }
    const auto key_id = tg3ds::mtproto::derive_auth_key_id(auth_key);
    std::printf("AUTH OK in %" PRId64 " ms: auth_key_id=", elapsed_ms);
    for (const auto byte : key_id) std::printf("%02x", byte);
    std::printf(" time_offset=%" PRId64 " salt=%016" PRIx64 "\n", time_offset,
                static_cast<std::uint64_t>(server_salt));
    return 0;
}
