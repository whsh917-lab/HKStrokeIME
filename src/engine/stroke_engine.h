#pragma once

#include "../common/types.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hkstroke {

struct EngineStats {
    uint32_t entry_count     = 0;
    uint32_t trie_node_count = 0;
    uint32_t pred_key_count  = 0;
    uint32_t pred_item_count = 0;
    uint32_t user_unigrams   = 0;
    uint32_t user_bigrams    = 0;
};

class StrokeEngine {
public:
    StrokeEngine();
    ~StrokeEngine();

    StrokeEngine(const StrokeEngine&) = delete;
    StrokeEngine& operator=(const StrokeEngine&) = delete;

    // Load compiled binary dictionary (dict/hk_stroke.bin). Safe to call once on ActivateEx.
    bool LoadDictionary(const std::wstring& bin_path);
    bool IsLoaded() const noexcept;

    // Adaptive local user frequency learning (portable_data/user_dict.json).
    bool LoadUserDict(const std::wstring& user_dict_path);
    bool SaveUserDict(const std::wstring& user_dict_path) const;
    void ClearUserDict();

    // Full-stroke query ('1'-'5' and '*' wildcard). NO 3+3 truncation! NO 出碼 hints!
    // Exact matches always rank ahead of longer prefix matches, sorted by HK freq + user boost.
    std::vector<Candidate> QueryStrokes(const StrokeCode& code, size_t max_results = 90) const;

    // Instant iPhone-style next-word / phrase prediction (聯想字) for the given committed context.
    // Uses up to 3-char suffix context (longest match boosted) merged with user bigrams.
    std::vector<Candidate> QueryPredictions(const std::wstring& context_suffix, size_t max_results = 27) const;

    // Records a user commit (stroke lookup or chained prediction), updates context buffer
    // and adaptive local frequency counts. Returns updated trailing context (up to 6 chars).
    std::wstring RecordCommit(const std::wstring& committed_text,
                              const StrokeCode& used_stroke_code,
                              bool enable_learning = true);

    void ClearContext() noexcept;
    const std::wstring& CurrentContext() const noexcept;
    bool IsUserDictDirty() const noexcept;

    EngineStats GetStats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace hkstroke
