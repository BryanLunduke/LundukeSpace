// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Local high-score table (top 10), stored as a small text file.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace space {

struct ScoreEntry {
    std::string name;  // three letters
    long score = 0;
    int wave = 1;
};

class HighScores {
public:
    static constexpr size_t kSize = 10;

    HighScores() = default;
    static HighScores defaults();

    const std::vector<ScoreEntry> &entries() const { return e_; }
    bool qualifies(long score) const;
    // Insert and return the 0-based rank, or -1 when it did not make the table.
    // A tie goes below the scores already there.
    int insert(ScoreEntry entry);
    long best() const { return e_.empty() ? 0 : e_.front().score; }

    std::string serialize() const;
    // Tolerant: bad lines are skipped. *ok (if given) is false when the text is
    // not a score table at all (no header) or every line in it is bad.
    static HighScores parse(const std::string &text, bool *ok = nullptr);
    static constexpr std::uintmax_t kMaxFileBytes = 65536;

    // True when the file was read. A missing file returns false and changes
    // nothing; a damaged one is renamed to <path>.bad, returns false and
    // changes nothing (so the caller's defaults stay).
    bool load(const std::string &path);
    bool save(const std::string &path) const;  // write a temp file, then rename

private:
    std::vector<ScoreEntry> e_;
};

std::string clean_initials(const std::string &s);

}  // namespace space
