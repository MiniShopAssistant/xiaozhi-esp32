#ifndef BANBANHMI_ES3C28P_TEXT_PAGER_H
#define BANBANHMI_ES3C28P_TEXT_PAGER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

enum class PagerState : uint8_t {
    kEmpty,          // No text -> show placeholder, hide page indicator
    kSinglePage,     // 1 page -> show content, hide page indicator, no timer
    kAutoRunning,    // >= 2 pages, auto-advancing towards the last page
    kPaused,         // >= 2 pages, user tapped to pause (or wrapped to page 0)
    kFinishedAtEnd,  // >= 2 pages, auto-advance finished at the last page
};

struct TextPage {
    std::string text;          // 1 line (user) or 1-2 lines joined by '\n' (assistant)
    uint16_t char_count = 0;   // UTF-8 codepoint count on this page (excluding '\n')
    uint32_t duration_ms = 0;  // clamp(1800, 4000, 900 + 55 * min(char_count, 56))
};

class PagedTextBlock {
public:
    static constexpr uint16_t kDefaultMaxWidthPx = 176;
    static constexpr size_t kDefaultMaxInputBytes = 1024;
    static constexpr uint32_t kMinPageDurationMs = 1800;
    static constexpr uint32_t kMaxPageDurationMs = 4000;

    static constexpr uint32_t ComputePageDurationMs(uint16_t char_count) {
        const uint32_t capped = (char_count < 56u) ? static_cast<uint32_t>(char_count) : 56u;
        const uint32_t raw = 900u + 55u * capped;
        if (raw < kMinPageDurationMs) {
            return kMinPageDurationMs;
        }
        if (raw > kMaxPageDurationMs) {
            return kMaxPageDurationMs;
        }
        return raw;
    }

    explicit PagedTextBlock(uint16_t max_width_px = kDefaultMaxWidthPx,
                            uint8_t max_lines_per_page = 1,
                            size_t max_input_bytes = kDefaultMaxInputBytes);

    // Sanitizes, caps, wraps and paginates `raw_text`.
    // Returns false (no-op, preserving page and timer state) when the sanitized text is unchanged.
    bool SetText(std::string_view raw_text);

    // Clears all content back to kEmpty. Returns true if state changed.
    bool Clear();

    // Advances to the next page while kAutoRunning; moves to kFinishedAtEnd after the last page.
    // Returns true if page or state changed.
    bool OnTimerTick();

    // Handles a direct tap on the card (FR-015): pauses immediately (even within first 500 ms),
    // advances when paused, wraps from end to page 0 (paused), and resumes on the following tap.
    // Returns true if page or state changed.
    bool OnTap();

    PagerState state() const { return state_; }
    bool empty() const { return state_ == PagerState::kEmpty; }
    bool has_multiple_pages() const { return pages_.size() >= 2; }
    bool should_run_timer() const { return state_ == PagerState::kAutoRunning && pages_.size() >= 2; }
    bool is_paused() const { return state_ == PagerState::kPaused; }
    bool wrapped_to_start() const { return wrapped_to_start_; }
    size_t page_count() const { return pages_.size(); }
    size_t current_page_index() const { return current_page_; }
    const std::string& full_text() const { return full_text_; }
    const std::vector<TextPage>& pages() const { return pages_; }

    const TextPage* current_page() const {
        if (current_page_ >= pages_.size()) {
            return nullptr;
        }
        return &pages_[current_page_];
    }

    uint32_t current_duration_ms() const {
        if (!should_run_timer() || current_page_ >= pages_.size()) {
            return 0;
        }
        return pages_[current_page_].duration_ms;
    }

    // Returns "i/N" when page_count >= 2, or empty string when empty / single page.
    std::string FormatIndicator() const;

private:
    uint16_t max_width_px_;
    uint8_t max_lines_per_page_;
    size_t max_input_bytes_;

    std::string full_text_;
    std::vector<TextPage> pages_;
    size_t current_page_ = 0;
    PagerState state_ = PagerState::kEmpty;
    bool wrapped_to_start_ = false;
};

#endif  // BANBANHMI_ES3C28P_TEXT_PAGER_H
