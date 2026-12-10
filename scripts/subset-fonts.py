"""Subset the dedicated Arabic/Hebrew glyph fonts to exactly the characters
used by the transcription resources and reader UI, emitting small woff2 files."""
import json, glob, unicodedata
from fontTools import subset

def collect_chars():
    chars = set()
    for path in glob.glob("src/data/transcriptions/*/*.json"):
        data = json.load(open(path, encoding="utf-8"))
        for p in data["paragraphs"]:
            chars.update(p["n"])
            chars.update(p["text"])
    # UI labels / shared punctuation kept available in both subsets
    chars.update(" .,;:!?()[]{}<>«»-–—…⟨⟩/\\'\"0123456789")
    return chars

def subset_font(src, dst, extra_ranges, chars):
    keep = {c for c in chars}
    opts = subset.Options()
    opts.flavor = "woff2"
    opts.desubroutinize = True
    opts.layout_features = ["*"]          # keep Arabic shaping (init/medi/fina/liga)
    opts.name_IDs = [1, 2, 4]
    opts.notdef_outline = True
    opts.recalc_bounds = True
    opts.drop_tables += ["FFTM"]
    ttfont = subset.load_font(src, opts)
    subsetter = subset.Subsetter(options=opts)
    subsetter.populate(text="".join(sorted(keep)))
    subsetter.subset(ttfont)
    subset.save_font(ttfont, dst, opts)

chars = collect_chars()
subset_font(".fontcache/NotoNaskhArabic-Regular.ttf", "public/fonts/naskh-subset.woff2", None, chars)
subset_font(".fontcache/NotoSansHebrew-Regular.ttf", "public/fonts/hebrew-subset.woff2", None, chars)
print("subsets written")
