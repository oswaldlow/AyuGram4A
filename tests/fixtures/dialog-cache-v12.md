Synthetic pinned-dialog cache v12 fixture; no account/session data.

Account 42, an Inbox user 1234 and an archived channel 1235; both lists have
one pinned entry. One outgoing message 77 contains `cached before upgrade`.
Local/server inbox deliberately differ (77/70), so migration must preserve
an unacknowledged read range, not flatten it into an acknowledged range.
Outbox watermark 68 must stay independent. Account pts=120, channel pts=321.

The bytes follow the v12 little-endian wire layout independently of the
current serializer. Messages have no v13 topic_id suffix and there are no
v13 forum/topic-history vectors. The last 32 bytes are SHA-256 of the payload.
Do not regenerate this fixture using the current serializer: it exercises
historical compatibility, including primary -> current -> v12 backup recovery.
