# Unicode emoji keyboard data

Source: https://www.unicode.org/Public/17.0.0/emoji/emoji-test.txt
Unicode Emoji17.0, CLDR keyboard order. Downloaded2026-09-06.
SHA-256: `1d8a944f88d7952f7ef7c5167fef3c67995bcae24543949710231b03a201acda`.
License: [Unicode License v3](../../licenses/Unicode-LICENSE.txt).

`tools/build_emoji_categories.py` emits a static keyboard catalog:1914 fully
qualified base emoji in nine source groups, preserving subgroup/entry order.
Flags and ZWJ sequences are complete strings. Components and duplicate
qualification forms are excluded. Skin-tone variants remain displayable and
available through recents; a tone selector is separate work, not thousands of
additional keyboard cells. Every emitted key must exist in the checked pack.
The catalog requires no runtime sorting, heap allocation, or file reads.

Update the source, its pinned hash and matching artwork together, regenerate
the header, then run `--check`, core and native keyboard acceptance. Adding a
new source group deliberately fails until its tab and geometry are reviewed.
Both the ARM build and host gate reject a stale generated catalog.
