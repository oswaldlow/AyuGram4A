#!/usr/bin/env python3
"""Subset before mkbcfnt so unused TTF-wide advances do not inflate every cell.
Run with fontTools. Preserves every mapped codepoint used by our BCFNT whitelist,
its glyph outlines and horizontal metrics; glyph hinting is retained.
"""
import hashlib
import json
from pathlib import Path
from fontTools import subset
from fontTools.ttLib import TTFont
from make_font_whitelist import RANGES, LEGACY_EMOJI_RANGES, LEGACY_EMOJI_SINGLETONS

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [('NotoSans-Bold.ttf','Telegram3DS-Bold.ttf'),
           ('NotoSans-Italic.ttf','Telegram3DS-Italic.ttf'),
           ('NotoSans-BoldItalic.ttf','Telegram3DS-BoldItalic.ttf'),
           ('NotoSansMono-Regular.ttf','Telegram3DS-Mono.ttf')]

def main():
    codes = {c for a,b in RANGES + LEGACY_EMOJI_RANGES for c in range(a,b+1)}
    codes.update(LEGACY_EMOJI_SINGLETONS)
    report = {}
    for source, dest in SOURCES:
        original = TTFont(ROOT/'assets'/source, recalcTimestamp=False)
        before = original.getBestCmap()
        wanted = codes & before.keys()
        metrics = {cp: original['hmtx'][before[cp]] for cp in wanted}
        font = TTFont(ROOT/'assets'/source, recalcTimestamp=False)
        options = subset.Options()
        options.recalc_bounds = True
        options.recalc_timestamp = False
        options.name_IDs = ['*']
        options.name_legacy = True
        options.name_languages = ['*']
        sub = subset.Subsetter(options); sub.populate(unicodes=wanted); sub.subset(font)
        # Name derivative fonts explicitly; original copyrights/license remain.
        for record in font['name'].names:
            if record.nameID in (1,3,4,6,16,17):
                value = 'Telegram3DS ' + dest.removeprefix('Telegram3DS-').removesuffix('.ttf')
                if record.nameID == 6: value = value.replace(' ', '-')
                record.string = value.encode(record.getEncoding())
        path=ROOT/'assets'/dest; font.save(path)
        baked = TTFont(path); cmap=baked.getBestCmap()
        assert wanted <= cmap.keys()
        for cp in wanted:
            assert baked['hmtx'][cmap[cp]] == metrics[cp]
            # Every retained outline and its TrueType hints must match exactly.
            assert baked['glyf'][cmap[cp]].getCoordinates(baked['glyf']) == original['glyf'][before[cp]].getCoordinates(original['glyf'])
        report[dest]={'source':source,'sha256':hashlib.sha256(path.read_bytes()).hexdigest(),
                      'glyphs':len(wanted),'original_max_advance':original['hhea'].advanceWidthMax,
                      'subset_max_advance':baked['hhea'].advanceWidthMax,
                      'outlines_and_advances_equal':True}
    (ROOT/'assets/RichTextFonts.SUBSET.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))
if __name__ == '__main__': main()
