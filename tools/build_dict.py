#!/usr/bin/env python3
"""
Compile open-source Rime stroke & Cantonese dictionaries plus HK-specific
variants and unfiltered Cantonese slang/profanity into dict/hk_stroke.bin.

Matches src/engine/binary_format.h byte-for-byte.
Strictly full-stroke 5-ary trie (NO 3+3 truncation).
"""

from __future__ import annotations

import collections
import pathlib
import struct
import time
from typing import Dict, List, Set, Tuple

ROOT = pathlib.Path(__file__).resolve().parent.parent
RAW_DIR = ROOT / "data" / "raw"
DATA_DIR = ROOT / "data"
OUT_PATH = ROOT / "dict" / "hk_stroke.bin"

DICT_MAGIC = b"HKSTRK01"
DICT_VERSION = 1

FLAG_SINGLE_CHAR = 1 << 0
FLAG_HK_SLANG = 1 << 1
FLAG_HK_PROFANITY = 1 << 2
FLAG_VARIANT_STROKE = 1 << 3

TOP_K_PER_NODE = 32
MAX_PRED_PER_CTX = 24
MAX_PRED_PHRASE_LEN = 8
MAX_SCORE = 2_000_000_000  # Leave headroom for uint32_t + user learning boosts

TRANS_HSPNZ = str.maketrans("hspnz", "12345")


def fnv1a_64(data: bytes) -> int:
    h = 14695981039346656037
    mask = (1 << 64) - 1
    for b in data:
        h ^= b
        h = (h * 1099511628211) & mask
    return h


def is_valid_stroke_code(code: str) -> bool:
    return bool(code) and all(c in "12345" for c in code)


def is_han_ideograph(ch: str) -> bool:
    """Keep real Han/CJK ideographs (BMP + Ext A-J + Compat + 〇); exclude Tangut, Khitan, Nushu, CJK Strokes, radicals."""
    cp = ord(ch)
    return (
        cp == 0x3007  # 〇
        or (0x3400 <= cp <= 0x4DBF)    # CJK Extension A
        or (0x4E00 <= cp <= 0x9FFF)    # CJK Unified Ideographs (BMP)
        or (0xF900 <= cp <= 0xFAFF)    # CJK Compatibility Ideographs
        or (0x20000 <= cp <= 0x2A6DF)  # CJK Extension B (incl. HK profanity 𨳒 𨳍 𨶙 𨳊)
        or (0x2A700 <= cp <= 0x2EBEF)  # CJK Extensions C, D, E, F
        or (0x2EBF0 <= cp <= 0x2EE5F)  # CJK Extension I
        or (0x2F800 <= cp <= 0x2FA1F)  # CJK Compatibility Ideographs Supplement
        or (0x30000 <= cp <= 0x3347F)  # CJK Extensions G, H, J
    )


def is_clean_pred_text(s: str, allow_ascii_mixed: bool = False) -> bool:
    if not s or len(s) > MAX_PRED_PHRASE_LEN:
        return False
    # Reject strings containing control chars, spaces, tabs, or ASCII digits (e.g. 到2046, 國51區)
    if any(ord(c) < 0x20 or c.isspace() or c.isascii() and c.isdigit() for c in s):
        return False
    # Pure CJK/HK phrase
    if all(not c.isascii() for c in s):
        return any(
            (0x3400 <= ord(c) <= 0x9FFF)
            or (0xF900 <= ord(c) <= 0xFAFF)
            or (0x20000 <= ord(c) <= 0x323AF)
            for c in s
        )
    # Only allow mixed/ASCII slang if explicitly curated in hk_slang_profanity.tsv
    return allow_ascii_mixed


def parse_rime_yaml_rows(path: pathlib.Path) -> List[List[str]]:
    rows: List[List[str]] = []
    in_data = False
    with open(path, encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if not in_data:
                if s == "...":
                    in_data = True
                continue
            if not s or s.startswith("#"):
                continue
            rows.append(s.split("\t"))
    return rows


def load_essay(path: pathlib.Path) -> Dict[str, int]:
    out: Dict[str, int] = {}
    if not path.exists():
        return out
    with open(path, encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\r\n").split("\t")
            if len(p) >= 2 and p[0]:
                try:
                    w = int(p[1])
                except ValueError:
                    continue
                if w > out.get(p[0], -1):
                    out[p[0]] = w
    return out


def build_dictionary() -> None:
    t0 = time.perf_counter()
    print("[build_dict] Loading raw sources...")

    # 1. Load frequency corpora
    essay_yue = load_essay(RAW_DIR / "essay-cantonese.txt")
    essay_trad = load_essay(RAW_DIR / "essay.txt")
    print(f"  essay-cantonese: {len(essay_yue):,} entries")
    print(f"  essay (trad):    {len(essay_trad):,} entries")

    # 2. Load Cantonese chars (ensures all authentic Cantonese chars get baseline score)
    jyut_chars: Set[str] = set()
    for r in parse_rime_yaml_rows(RAW_DIR / "jyut6ping3.chars.dict.yaml"):
        if r and len(r[0]) == 1:
            jyut_chars.add(r[0])
    print(f"  jyut6ping3 chars: {len(jyut_chars):,} unique chars")

    # 3. Load stroke codes (full stroke only, NO 3+3; strictly Han ideographs)
    char_strokes: Dict[str, List[str]] = collections.defaultdict(list)
    char_stroke_seen: Dict[str, Set[str]] = collections.defaultdict(set)
    char_flags: Dict[str, int] = collections.defaultdict(lambda: FLAG_SINGLE_CHAR)
    skipped_non_han = 0

    for r in parse_rime_yaml_rows(RAW_DIR / "stroke.dict.yaml"):
        if len(r) < 2:
            continue
        ch, raw_code = r[0], r[1]
        if len(ch) != 1:
            continue
        if not is_han_ideograph(ch):
            skipped_non_han += 1
            continue
        code = raw_code.translate(TRANS_HSPNZ)
        if not is_valid_stroke_code(code):
            continue
        if code not in char_stroke_seen[ch]:
            char_stroke_seen[ch].add(code)
            char_strokes[ch].append(code)

    print(f"  stroke.dict.yaml: {len(char_strokes):,} Han chars, "
          f"{sum(len(v) for v in char_strokes.values()):,} full-stroke codes "
          f"(skipped {skipped_non_han:,} non-Han rows: Tangut/Khitan/strokes/radicals)")

    # 4. Compute base character scores (HK Cantonese first; demote strictly Simplified-only chars!)
    simp_only: Set[str] = set()
    st_path = RAW_DIR / "STCharacters.txt"
    if st_path.exists():
        protected_hk = set(
            "係唔冇嘅咗哋嗰啲喺咁佢睇瞓搵拎攞屌𨳒撚𨳍柒𨶙鳩𨳊尻閪屄才了不也出手心方王火月日水木金土"
        )
        with open(st_path, encoding="utf-8") as f:
            for line in f:
                p = line.rstrip("\r\n").split("\t")
                if len(p) != 2:
                    continue
                k, vs = p[0], p[1].split(" ")
                if k not in vs and k not in protected_hk and essay_yue.get(k, 0) < 5000:
                    simp_only.add(k)
    print(f"  OpenCC Simplified-only demotion set: {len(simp_only):,} chars")

    char_score: Dict[str, int] = {}
    for ch in char_strokes:
        if ch in simp_only:
            char_score[ch] = 1  # Keep reachable on full stroke, but strictly below HK Trad & prefixes
            continue
        s_yue = essay_yue.get(ch, 0)
        s_trad = int(essay_trad.get(ch, 0) * 0.35)
        score = max(s_yue, s_trad)
        if score == 0:
            if ch in jyut_chars:
                score = 200  # Common Cantonese char set baseline
            elif 0x4E00 <= ord(ch) <= 0x9FFF:
                score = 20   # BMP CJK baseline
            else:
                score = 5    # CJK Extension baseline
        else:
            score = min(score, MAX_SCORE)
            # Small bonus for chars explicitly in jyut6ping3 charset
            if ch in jyut_chars:
                score = min(score + 50, MAX_SCORE)
        # Demote rare/classical '云' slightly so '雲' / common HK chars win on short prefixes
        if ch == "云":
            score = min(score, 80)
        char_score[ch] = score

    # 5. Apply data/hk_stroke_variants.tsv
    variant_count = 0
    variants_path = DATA_DIR / "hk_stroke_variants.tsv"
    if variants_path.exists():
        with open(variants_path, encoding="utf-8") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                p = s.split("\t")
                if len(p) < 2:
                    continue
                ch, code = p[0], p[1]
                boost = int(p[2]) if len(p) >= 3 and p[2].isdigit() else 0
                if len(ch) != 1 or not is_valid_stroke_code(code):
                    continue
                if code not in char_stroke_seen[ch]:
                    char_stroke_seen[ch].add(code)
                    char_strokes[ch].append(code)
                    variant_count += 1
                char_flags[ch] |= FLAG_VARIANT_STROKE
                if boost > 0:
                    char_score[ch] = min(max(char_score.get(ch, 0), boost), MAX_SCORE)
    print(f"  hk_stroke_variants.tsv: {variant_count:,} new alternate stroke codes added")

    # 6. Collect phrases + apply data/hk_slang_profanity.tsv (UNFILTERED)
    phrases: Dict[str, Tuple[int, int]] = {}  # text -> (score, flags)

    def add_phrase(text: str, score: int, flags: int = 0, allow_ascii_mixed: bool = False) -> None:
        if not is_clean_pred_text(text, allow_ascii_mixed=allow_ascii_mixed) or len(text) < 2:
            return
        sc = min(max(score, 1), MAX_SCORE)
        prev = phrases.get(text)
        if prev is None:
            phrases[text] = (sc, flags)
        else:
            phrases[text] = (max(prev[0], sc), prev[1] | flags)

    # First: essay-cantonese multi-char phrases
    for text, w in essay_yue.items():
        if len(text) >= 2 and w >= 50:
            add_phrase(text, w, 0)

    # Second: essay.txt traditional phrases (scaled 0.30x so Cantonese wins)
    for text, w in essay_trad.items():
        if len(text) >= 2 and w >= 200:
            add_phrase(text, int(w * 0.30), 0)

    # Third: jyut6ping3.words.dict.yaml (moderate baseline for authentic Cantonese vocab)
    for r in parse_rime_yaml_rows(RAW_DIR / "jyut6ping3.words.dict.yaml"):
        if r and len(r[0]) >= 2:
            add_phrase(r[0], 1500, 0)

    # Fourth: skip uncurated jyut6ping3.lettered.dict.yaml from Chinese prediction
    # (prevents junk tokens like dog-dog, cut, qq, BB from polluting Chinese predictions;
    # curated authentic mixed HK slang like 鳩up, hea做, chur爆 come from hk_slang_profanity.tsv!)

    # Fifth: curated authentic HK slang & unfiltered profanity (highest fidelity!)
    slang_path = DATA_DIR / "hk_slang_profanity.tsv"
    slang_loaded = 0
    profanity_loaded = 0
    if slang_path.exists():
        with open(slang_path, encoding="utf-8") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                p = s.split("\t")
                if len(p) < 3:
                    continue
                text, sc_str, cat = p[0], p[1], p[2].lower()
                try:
                    sc = int(sc_str)
                except ValueError:
                    continue
                fl = 0
                if cat == "profanity":
                    fl = FLAG_HK_PROFANITY | FLAG_HK_SLANG
                    profanity_loaded += 1
                elif cat in ("slang", "gaming"):
                    fl = FLAG_HK_SLANG
                slang_loaded += 1
                if len(text) == 1:
                    char_score[text] = min(max(char_score.get(text, 0), sc), MAX_SCORE)
                    char_flags[text] |= fl
                else:
                    add_phrase(text, sc, fl, allow_ascii_mixed=True)

    print(f"  hk_slang_profanity.tsv: {slang_loaded:,} entries ({profanity_loaded:,} profanity)")
    print(f"  total merged phrases:   {len(phrases):,}")

    # 7. Build string pool (offset 0 = empty string "")
    str_buf = bytearray(b"\x00")
    str_offsets: Dict[str, int] = {"": 0}

    def intern(text: str) -> int:
        off = str_offsets.get(text)
        if off is not None:
            return off
        off = len(str_buf)
        str_buf.extend(text.encode("utf-8"))
        str_buf.append(0)
        str_offsets[text] = off
        return off

    # 8. Build DictEntry[] (single chars sorted by score desc, then phrases sorted by score desc)
    # Using score-desc ordering means trie exact/top-K insertion can stay fast & deterministic!
    entries: List[Tuple[int, int, int, int, int]] = []  # (text_off, stroke_off, score, char_len, flags)
    char_to_entry_idx: Dict[str, int] = {}

    sorted_chars = sorted(
        char_strokes.keys(),
        key=lambda c: (-char_score.get(c, 0), ord(c)),
    )
    for ch in sorted_chars:
        text_off = intern(ch)
        stroke_off = intern(char_strokes[ch][0]) if char_strokes[ch] else 0
        sc = char_score.get(ch, 0)
        fl = char_flags.get(ch, FLAG_SINGLE_CHAR)
        idx = len(entries)
        entries.append((text_off, stroke_off, sc, 1, fl))
        char_to_entry_idx[ch] = idx

    # Also add single chars from hk_slang_profanity that might lack stroke codes (none expected)
    entry_scores = [e[2] for e in entries]
    print(f"  single-char DictEntry:  {len(entries):,}")

    # Note: multi-char phrases are stored in pred_items (and optionally DictEntry for stats/lookup).
    # Adding top phrases (score >= 1500) to DictEntry keeps binary lean while preserving full metadata.
    sorted_phrases = sorted(
        phrases.items(),
        key=lambda kv: (-kv[1][0], kv[0]),
    )
    phrase_entry_count = 0
    for text, (sc, fl) in sorted_phrases:
        if sc >= 5000 or (fl & (FLAG_HK_SLANG | FLAG_HK_PROFANITY)):
            entries.append((intern(text), 0, sc, len(text), fl))
            phrase_entry_count += 1
    print(f"  multi-char DictEntry:   {phrase_entry_count:,} (total entries={len(entries):,})")

    # 9. Build compact 5-ary full-stroke trie
    # Use parallel arrays for fast, low-memory construction in Python.
    print("[build_dict] Building 5-ary full-stroke trie...")
    t_trie = time.perf_counter()
    NONE_U32 = 0xFFFFFFFF

    c0: List[int] = [NONE_U32]
    c1: List[int] = [NONE_U32]
    c2: List[int] = [NONE_U32]
    c3: List[int] = [NONE_U32]
    c4: List[int] = [NONE_U32]
    children_cols = (c0, c1, c2, c3, c4)

    # node_exact[node_id] = list of entry_idx
    node_exact: Dict[int, List[int]] = {}
    # node_top[node_id] = list of entry_idx (inserted in global score-desc order!)
    # Because we iterate chars in score-desc order, the first TOP_K_PER_NODE distinct
    # entries visiting a node are automatically the exact highest-scoring top-K!
    # Wait: exact matches are also kept in node_exact (and excluded/included properly).
    node_top_lists: List[List[int]] = [[]]

    for ch in sorted_chars:
        eidx = char_to_entry_idx[ch]
        for code in char_strokes[ch]:
            cur = 0
            # Note: root node top list also records top K overall chars
            if len(node_top_lists[0]) < TOP_K_PER_NODE:
                if not node_top_lists[0] or node_top_lists[0][-1] != eidx:
                    if eidx not in node_top_lists[0]:
                        node_top_lists[0].append(eidx)

            for digit in code:
                d = ord(digit) - 49  # '1'->0 .. '5'->4
                col = children_cols[d]
                nxt = col[cur]
                if nxt == NONE_U32:
                    nxt = len(c0)
                    col[cur] = nxt
                    c0.append(NONE_U32)
                    c1.append(NONE_U32)
                    c2.append(NONE_U32)
                    c3.append(NONE_U32)
                    c4.append(NONE_U32)
                    node_top_lists.append([])
                cur = nxt
                tl = node_top_lists[cur]
                if len(tl) < TOP_K_PER_NODE:
                    # Deduplicate when a char has multiple alternate stroke orders sharing a prefix
                    if eidx not in tl:
                        tl.append(eidx)

            ex = node_exact.get(cur)
            if ex is None:
                node_exact[cur] = [eidx]
            else:
                if eidx not in ex:
                    ex.append(eidx)

    node_count = len(c0)
    print(f"  trie built in {time.perf_counter()-t_trie:.2f}s: {node_count:,} nodes")

    # Flatten trie exact and top arrays
    trie_exact_arr: List[int] = []
    trie_top_arr: List[int] = []
    trie_nodes_packed = bytearray(node_count * 32)
    node_struct = struct.Struct("<5IIHIH")

    for nid in range(node_count):
        ex = node_exact.get(nid)
        if ex:
            # Already in score-desc order because sorted_chars was score-desc
            ex_off = len(trie_exact_arr)
            ex_cnt = min(len(ex), 0xFFFF)
            trie_exact_arr.extend(ex[:ex_cnt])
        else:
            ex_off = 0
            ex_cnt = 0

        tl = node_top_lists[nid]
        if tl:
            top_off = len(trie_top_arr)
            top_cnt = min(len(tl), 0xFFFF)
            trie_top_arr.extend(tl[:top_cnt])
        else:
            top_off = 0
            top_cnt = 0

        node_struct.pack_into(
            trie_nodes_packed,
            nid * 32,
            c0[nid], c1[nid], c2[nid], c3[nid], c4[nid],
            ex_off, ex_cnt,
            top_off, top_cnt,
        )

    print(f"  trie_exact: {len(trie_exact_arr):,} uint32s, trie_top: {len(trie_top_arr):,} uint32s")

    # 10. Build multi-context (1-, 2-, 3-char suffix) prediction table
    print("[build_dict] Building multi-context prediction table...")
    t_pred = time.perf_counter()

    # Map ctx -> dict[next_text -> (max_score, flags)]
    pred_map: Dict[str, Dict[str, Tuple[int, int]]] = collections.defaultdict(dict)

    def add_pred(ctx: str, nxt: str, score: int, flags: int) -> None:
        if not ctx or not nxt or len(ctx) > 3:
            return
        if score <= 0:
            return
        d = pred_map[ctx]
        prev = d.get(nxt)
        if prev is None:
            # Soft memory cap: only prune when wildly large later
            d[nxt] = (score, flags)
        else:
            d[nxt] = (max(prev[0], score), prev[1] | flags)

    # Use all phrases with meaningful score or HK slang/profanity flag
    # (Skip ultra-low-score junk to keep binary lean and prediction crisp)
    for text, (sc, fl) in sorted_phrases:
        is_curated = bool(fl & (FLAG_HK_SLANG | FLAG_HK_PROFANITY))
        if not is_curated and sc < 1500:
            continue
        L = len(text)
        # Prefix -> full remainder (strongest signal, iPhone-style phrase completion)
        for k in (1, 2, 3):
            if k < L:
                ctx = text[:k]
                rem = text[k:]
                add_pred(ctx, rem, sc, fl)
                # Also add immediate single next char if remainder is multi-char
                # (slightly lower than full phrase so exact curated chains shine)
                if len(rem) > 1 and not rem[0].isascii() and (is_curated or sc >= 5000):
                    add_pred(ctx, rem[0], int(sc * 0.85), fl)

        # Interior sliding bigrams/trigrams for high-frequency phrases & all curated HK phrases
        if L >= 3 and (is_curated or sc >= 8000):
            for i in range(1, L - 1):
                for k in (1, 2):
                    if i + k < L:
                        ctx = text[i : i + k]
                        rem = text[i + k :]
                        if len(rem) <= 4:
                            add_pred(ctx, rem, int(sc * 0.55), fl)

    # Sentence-starter predictions after HK sentence punctuation (。？！)
    sentence_starters = [
        ("我", 500000), ("你", 460000), ("佢", 440000), ("係", 400000),
        ("唔", 380000), ("好", 360000), ("真係", 340000), ("而家", 320000),
        ("不過", 300000), ("但係", 290000), ("所以", 280000), ("如果", 270000),
        ("其實", 260000), ("今日", 250000), ("聽日", 240000), ("唔該", 230000),
        ("多謝", 220000), ("冇問題", 210000), ("點解", 200000), ("係咪", 190000),
        ("屌", 180000),
    ]
    for punct in ("。", "？", "！"):
        for starter, sc in sentence_starters:
            add_pred(punct, starter, sc, 0)

    # Build sorted PredKey[] and PredItem[]
    pred_records: List[Tuple[int, str, List[Tuple[str, int, int]]]] = []
    for ctx, nxt_dict in pred_map.items():
        # Filter to top MAX_PRED_PER_CTX distinct continuations
        items = sorted(
            ((nxt, val[0], val[1]) for nxt, val in nxt_dict.items()),
            key=lambda it: (-it[1], len(it[0]), it[0]),
        )[:MAX_PRED_PER_CTX]
        ctx_bytes = ctx.encode("utf-8")
        h = fnv1a_64(ctx_bytes)
        pred_records.append((h, ctx, items))

    pred_records.sort(key=lambda rec: (rec[0], rec[1]))

    pred_keys_packed = bytearray(len(pred_records) * 20)
    pred_key_struct = struct.Struct("<QIIHH")
    pred_items_list: List[Tuple[int, int, int, int]] = []

    for i, (h, ctx, items) in enumerate(pred_records):
        ctx_off = intern(ctx)
        item_off = len(pred_items_list)
        for nxt, sc, fl in items:
            pred_items_list.append((intern(nxt), min(sc, MAX_SCORE), fl, 0))
        pred_key_struct.pack_into(
            pred_keys_packed,
            i * 20,
            h, ctx_off, item_off, len(items), len(ctx),
        )

    pred_items_packed = bytearray(len(pred_items_list) * 12)
    pred_item_struct = struct.Struct("<IIHH")
    for i, (toff, sc, fl, res) in enumerate(pred_items_list):
        pred_item_struct.pack_into(pred_items_packed, i * 12, toff, sc, fl, res)

    print(f"  pred built in {time.perf_counter()-t_pred:.2f}s: "
          f"{len(pred_records):,} context keys, {len(pred_items_list):,} items")

    # 11. Pack DictEntry[] and assemble binary file with 4-byte section alignment
    entries_packed = bytearray(len(entries) * 16)
    entry_struct = struct.Struct("<IIIHH")
    for i, (toff, soff, sc, clen, fl) in enumerate(entries):
        entry_struct.pack_into(entries_packed, i * 16, toff, soff, sc, clen, fl)

    trie_exact_packed = struct.pack(f"<{len(trie_exact_arr)}I", *trie_exact_arr) if trie_exact_arr else b""
    trie_top_packed = struct.pack(f"<{len(trie_top_arr)}I", *trie_top_arr) if trie_top_arr else b""

    def align4(n: int) -> int:
        return (n + 3) & ~3

    header_size = 88
    str_off = header_size
    str_padded = bytes(str_buf) + b"\x00" * (align4(len(str_buf)) - len(str_buf))

    entries_off = str_off + len(str_padded)
    trie_nodes_off = entries_off + len(entries_packed)
    trie_exact_off = trie_nodes_off + len(trie_nodes_packed)
    trie_top_off = trie_exact_off + len(trie_exact_packed)
    pred_keys_off = trie_top_off + len(trie_top_packed)
    pred_items_off = pred_keys_off + len(pred_keys_packed)

    header = struct.pack(
        "<8sIIIIIIIIIIIIIIIIIIII",
        DICT_MAGIC,
        DICT_VERSION,
        0,  # flags
        str_off,
        len(str_buf),
        entries_off,
        len(entries),
        trie_nodes_off,
        node_count,
        trie_exact_off,
        len(trie_exact_arr),
        trie_top_off,
        len(trie_top_arr),
        pred_keys_off,
        len(pred_records),
        pred_items_off,
        len(pred_items_list),
        0, 0, 0, 0,  # reserved[4]
    )
    assert len(header) == header_size, f"Unexpected header size: {len(header)}"

    OUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    with open(OUT_PATH, "wb") as f:
        f.write(header)
        f.write(str_padded)
        f.write(entries_packed)
        f.write(trie_nodes_packed)
        f.write(trie_exact_packed)
        f.write(trie_top_packed)
        f.write(pred_keys_packed)
        f.write(pred_items_packed)

    total_bytes = OUT_PATH.stat().st_size
    print(f"[build_dict] Wrote {OUT_PATH} ({total_bytes / (1024*1024):.2f} MB) in {time.perf_counter()-t0:.2f}s")
    print(f"  string_pool: {len(str_buf)/1024:.1f} KB")
    print(f"  entries:     {len(entries_packed)/1024:.1f} KB ({len(entries):,})")
    print(f"  trie_nodes:  {len(trie_nodes_packed)/(1024*1024):.2f} MB ({node_count:,})")
    print(f"  trie_exact:  {len(trie_exact_packed)/1024:.1f} KB ({len(trie_exact_arr):,})")
    print(f"  trie_top:    {len(trie_top_packed)/1024:.1f} KB ({len(trie_top_arr):,})")
    print(f"  pred_keys:   {len(pred_keys_packed)/1024:.1f} KB ({len(pred_records):,})")
    print(f"  pred_items:  {len(pred_items_packed)/1024:.1f} KB ({len(pred_items_list):,})")

    # Sanity check key prediction chains
    print("[build_dict] Spot-checking prediction chains:")
    for ctx in ["屌", "仆", "冚", "戇", "黐", "唔", "冇", "佢", "收", "吹", "搞", "點"]:
        items = sorted(
            ((nxt, val[0]) for nxt, val in pred_map.get(ctx, {}).items()),
            key=lambda it: (-it[1], len(it[0]), it[0]),
        )[:8]
        print(f"  {ctx} -> {[x[0] for x in items]}")


if __name__ == "__main__":
    build_dictionary()
