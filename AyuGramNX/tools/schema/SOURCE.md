# Telegram API schema

`api.tl` is the Type Language schema of the Telegram API, layer 229, taken
from Telegram Desktop:

- URL: https://raw.githubusercontent.com/telegramdesktop/tdesktop/dev/Telegram/SourceFiles/mtproto/scheme/api.tl
- fetched: 2026-09-02
- license: GPL-3.0-or-later (Telegram Desktop), compatible with this project

`tools/gen_tl_walker.py` turns it into `include/tg3ds/mtproto/tl_schema_table.hpp`,
a constructor table covering only the types reachable from the objects this
client decodes (messages, updates, dialogs, users, contacts). The schema layer
the client announces in `initConnection` is read from this file, so the table
and the server always speak the same layer. To move to a newer layer:

```sh
curl -sSL -o tools/schema/api.tl <url above>
python3 tools/gen_tl_walker.py
./scripts/test-host.sh
```
