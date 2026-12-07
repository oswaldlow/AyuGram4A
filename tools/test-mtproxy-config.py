# alexbers/mtprotoproxy configuration used by scripts/test-proxy.sh.
# All three client modes are enabled at once so one instance serves the
# classic (plain secret), secure (dd) and fake-TLS (ee) probes.
import os

PORT = int(os.environ.get("MTPROXY_PORT", "18443"))
USERS = {"probe": os.environ.get("MTPROXY_SECRET", "0123456789abcdef0123456789abcdef")}
MODES = {"classic": True, "secure": True, "tls": True}
TLS_DOMAIN = os.environ.get("MTPROXY_DOMAIN", "www.google.com")
# Masking would forward unrecognised clients to TLS_DOMAIN; for a test a
# failed handshake must simply fail.
MASK = False
USE_MIDDLE_PROXY = False
PREFER_IPV6 = False
LISTEN_ADDR_IPV4 = "127.0.0.1"
LISTEN_ADDR_IPV6 = "::1"
STATS_PRINT_PERIOD = 3600
GET_TIME_PERIOD = 3600
