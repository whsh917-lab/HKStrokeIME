#pragma once

#include <cstdint>

namespace hkstroke::dict {

// Binary format for dict/hk_stroke.bin (little-endian, packed, zero external deps).
inline constexpr char     kDictMagic[8]   = { 'H', 'K', 'S', 'T', 'R', 'K', '0', '1' };
inline constexpr uint32_t kDictVersion    = 1;

#pragma pack(push, 1)

struct DictHeader {
    char     magic[8];
    uint32_t version;
    uint32_t flags;               // reserved (0)

    uint32_t string_pool_offset;  // UTF-8 null-terminated strings blob
    uint32_t string_pool_size;

    uint32_t entries_offset;      // Entry[] (chars & words/phrases)
    uint32_t entry_count;

    uint32_t trie_nodes_offset;   // TrieNode[] (5-ary full-stroke trie; root at index 0)
    uint32_t trie_node_count;

    uint32_t trie_exact_offset;   // uint32_t[] entry indices (exact match lists)
    uint32_t trie_exact_count;

    uint32_t trie_top_offset;     // uint32_t[] entry indices (precomputed top-K prefix lists)
    uint32_t trie_top_count;

    uint32_t pred_keys_offset;    // PredKey[] sorted by FNV-1a 64-bit hash of UTF-8 context
    uint32_t pred_key_count;

    uint32_t pred_items_offset;   // PredItem[] continuation candidates sorted by score desc
    uint32_t pred_item_count;

    uint32_t reserved[4];
};

// Dictionary entry (char or phrase).
struct DictEntry {
    uint32_t text_offset;   // Byte offset into string pool (null-terminated UTF-8)
    uint32_t stroke_offset; // Optional canonical stroke code offset into string pool (0 if phrase-only)
    uint32_t base_score;    // HK frequency score (higher = more frequent)
    uint16_t char_len;      // Unicode code point length (1 for single char)
    uint16_t flags;         // bit 0: single_char, bit 1: hk_slang, bit 2: hk_profanity, bit 3: variant_stroke
};

// 5-ary full-stroke trie node. Children correspond to strokes 1..5 (Heng, Shu, Pie, Dian, Zhe).
struct TrieNode {
    uint32_t child[5];      // Node index, or UINT32_MAX if absent
    uint32_t exact_offset;  // Start index into trie_exact array
    uint16_t exact_count;   // Number of exact matches (sorted by base_score desc)
    uint32_t top_offset;    // Start index into trie_top array
    uint16_t top_count;     // Precomputed top-K frequent entries in subtree (sorted by base_score desc)
};

// Context key for next-word / phrase prediction (1..3 char UTF-8 suffix).
struct PredKey {
    uint64_t ctx_hash;      // FNV-1a 64-bit hash of UTF-8 context string
    uint32_t ctx_offset;    // Offset into string pool (for collision verification)
    uint32_t item_offset;   // Start index into pred_items
    uint16_t item_count;    // Number of prediction items (sorted by score desc)
    uint16_t ctx_chars;     // 1, 2, or 3
};

struct PredItem {
    uint32_t text_offset;   // Offset into string pool (next char or phrase UTF-8)
    uint32_t score;         // Context transition + HK frequency score
    uint16_t flags;         // bit 1: hk_slang, bit 2: hk_profanity
    uint16_t reserved;
};

#pragma pack(pop)

inline constexpr uint64_t Fnv1a64(const char* data, uint32_t len) noexcept {
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t i = 0; i < len; ++i) {
        hash ^= static_cast<uint8_t>(data[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

} // namespace hkstroke::dict
