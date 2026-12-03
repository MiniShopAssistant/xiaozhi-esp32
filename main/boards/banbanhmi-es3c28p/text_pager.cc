#include "text_pager.h"

#include "vi_font_metrics.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

// Clamps a UTF-8 string view to at most `max_bytes` without splitting a multi-byte codepoint.
std::string_view ClampUtf8Bytes(std::string_view text, size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return text;
    }
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<uint8_t>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return text.substr(0, cut);
}

// Decodes one UTF-8 codepoint starting at `pos` and advances `pos`.
uint32_t NextUtf8Codepoint(std::string_view text, size_t& pos) {
    const size_t len = text.size();
    const uint8_t b0 = static_cast<uint8_t>(text[pos]);
    if (b0 < 0x80u) {
        pos += 1;
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && pos + 1 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        if ((b1 & 0xC0u) == 0x80u) {
            pos += 2;
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
    } else if ((b0 & 0xF0u) == 0xE0u && pos + 2 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(text[pos + 2]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            pos += 3;
            return ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
        }
    } else if ((b0 & 0xF8u) == 0xF0u && pos + 3 < len) {
        const uint8_t b1 = static_cast<uint8_t>(text[pos + 1]);
        const uint8_t b2 = static_cast<uint8_t>(text[pos + 2]);
        const uint8_t b3 = static_cast<uint8_t>(text[pos + 3]);
        if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
            pos += 4;
            return ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) |
                   (b3 & 0x3Fu);
        }
    }
    pos += 1;
    return 0;
}

uint32_t MeasureWordWidthPx(std::string_view word) {
    uint32_t width = 0;
    size_t pos = 0;
    while (pos < word.size()) {
        const uint32_t cp = NextUtf8Codepoint(word, pos);
        width += ViFont20GlyphAdvance(cp);
    }
    return width;
}

uint16_t CountUtf8CharsExcludingNewlines(std::string_view text) {
    size_t count = 0;
    for (unsigned char b : text) {
        if (b != '\n' && (b & 0xC0u) != 0x80u) {
            ++count;
        }
    }
    return static_cast<uint16_t>(std::min<size_t>(count, 0xFFFFu));
}

std::string TrimSpaces(std::string&& s) {
    size_t start = 0;
    while (start < s.size() && s[start] == ' ') {
        ++start;
    }
    size_t end = s.size();
    while (end > start && s[end - 1] == ' ') {
        --end;
    }
    if (start == 0 && end == s.size()) {
        return std::move(s);
    }
    return s.substr(start, end - start);
}

// Splits a single word wider than `max_width_px` along UTF-8 codepoint boundaries.
// Complete chunks are appended to `lines`; the final remainder is stored in `cur_line`/`cur_width`.
void PlaceOversizedWord(std::string_view word, uint16_t max_width_px,
                        std::vector<std::string>& lines, std::string& cur_line,
                        uint32_t& cur_width) {
    size_t pos = 0;
    while (pos < word.size()) {
        const size_t cp_start = pos;
        const uint32_t cp = NextUtf8Codepoint(word, pos);
        const uint32_t adv = ViFont20GlyphAdvance(cp);

        if (!cur_line.empty() && cur_width + adv > max_width_px) {
            lines.push_back(std::move(cur_line));
            cur_line.clear();
            cur_width = 0;
        }
        cur_line.append(word.data() + cp_start, pos - cp_start);
        cur_width += adv;
    }
}

std::vector<std::string> WrapTextToLines(std::string_view text, uint16_t max_width_px) {
    std::vector<std::string> lines;
    std::string cur_line;
    uint32_t cur_width = 0;
    const uint32_t space_width = ViFont20GlyphAdvance(' ');

    size_t i = 0;
    const size_t len = text.size();
    while (i < len) {
        while (i < len && text[i] == ' ') {
            ++i;
        }
        if (i >= len) {
            break;
        }
        const size_t word_start = i;
        while (i < len && text[i] != ' ') {
            ++i;
        }
        const std::string_view word = text.substr(word_start, i - word_start);
        const uint32_t word_width = MeasureWordWidthPx(word);

        if (cur_line.empty()) {
            if (word_width <= max_width_px) {
                cur_line.assign(word.data(), word.size());
                cur_width = word_width;
            } else {
                PlaceOversizedWord(word, max_width_px, lines, cur_line, cur_width);
            }
        } else if (cur_width + space_width + word_width <= max_width_px) {
            cur_line.push_back(' ');
            cur_line.append(word.data(), word.size());
            cur_width += space_width + word_width;
        } else {
            lines.push_back(std::move(cur_line));
            cur_line.clear();
            cur_width = 0;
            if (word_width <= max_width_px) {
                cur_line.assign(word.data(), word.size());
                cur_width = word_width;
            } else {
                PlaceOversizedWord(word, max_width_px, lines, cur_line, cur_width);
            }
        }
    }

    if (!cur_line.empty()) {
        lines.push_back(std::move(cur_line));
    }
    return lines;
}

}  // namespace

PagedTextBlock::PagedTextBlock(uint16_t max_width_px, uint8_t max_lines_per_page,
                               size_t max_input_bytes)
    : max_width_px_(max_width_px > 0 ? max_width_px : kDefaultMaxWidthPx),
      max_lines_per_page_(max_lines_per_page > 0 ? max_lines_per_page : 1),
      max_input_bytes_(max_input_bytes > 0 ? max_input_bytes : kDefaultMaxInputBytes) {}

bool PagedTextBlock::SetText(std::string_view raw_text) {
    const std::string_view clamped = ClampUtf8Bytes(raw_text, max_input_bytes_);
    std::string sanitized = TrimSpaces(SanitizeForViFont(clamped));

    if (sanitized == full_text_) {
        return false;
    }

    if (sanitized.empty()) {
        full_text_.clear();
        pages_.clear();
        current_page_ = 0;
        state_ = PagerState::kEmpty;
        wrapped_to_start_ = false;
        return true;
    }

    const std::vector<std::string> lines = WrapTextToLines(sanitized, max_width_px_);
    pages_.clear();
    pages_.reserve((lines.size() + max_lines_per_page_ - 1) / max_lines_per_page_);

    for (size_t idx = 0; idx < lines.size(); idx += max_lines_per_page_) {
        const size_t end = std::min(lines.size(), idx + max_lines_per_page_);
        TextPage page;
        for (size_t line_idx = idx; line_idx < end; ++line_idx) {
            if (line_idx > idx) {
                page.text.push_back('\n');
            }
            page.text.append(lines[line_idx]);
        }
        page.char_count = CountUtf8CharsExcludingNewlines(page.text);
        page.duration_ms = ComputePageDurationMs(page.char_count);
        pages_.push_back(std::move(page));
    }

    full_text_ = std::move(sanitized);
    current_page_ = 0;
    wrapped_to_start_ = false;
    state_ = (pages_.size() >= 2) ? PagerState::kAutoRunning : PagerState::kSinglePage;
    return true;
}

bool PagedTextBlock::Clear() {
    return SetText("");
}

bool PagedTextBlock::OnTimerTick() {
    if (state_ != PagerState::kAutoRunning || pages_.size() < 2) {
        return false;
    }
    if (current_page_ + 1 < pages_.size()) {
        ++current_page_;
        return true;
    }
    state_ = PagerState::kFinishedAtEnd;
    return true;
}

bool PagedTextBlock::OnTap() {
    if (pages_.size() < 2) {
        return false;
    }

    switch (state_) {
        case PagerState::kAutoRunning:
            state_ = PagerState::kPaused;
            wrapped_to_start_ = false;
            return true;

        case PagerState::kFinishedAtEnd:
            current_page_ = 0;
            state_ = PagerState::kPaused;
            wrapped_to_start_ = true;
            return true;

        case PagerState::kPaused:
            if (wrapped_to_start_) {
                wrapped_to_start_ = false;
                state_ = PagerState::kAutoRunning;
                return true;
            }
            if (current_page_ + 1 < pages_.size()) {
                ++current_page_;
                state_ = PagerState::kAutoRunning;
                return true;
            }
            current_page_ = 0;
            wrapped_to_start_ = true;
            return true;

        case PagerState::kEmpty:
        case PagerState::kSinglePage:
            return false;
    }
    return false;
}

std::string PagedTextBlock::FormatIndicator() const {
    if (pages_.size() < 2) {
        return "";
    }
    return std::to_string(current_page_ + 1) + "/" + std::to_string(pages_.size());
}
