// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Local high-score table (top 10), stored as a small text file.

#pragma once

#include <string>
#include <vector>

namespace space {

struct ScoreEntry {
    std::string name;  // three letters
    long score = 0;
    int wave = 1;
    char mode = 'S';  // S solo, L linked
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
    static HighScores parse(const std::string &text);  // tolerant; bad lines are skipped

    bool load(const std::string &path);
    bool save(const std::string &path) const;  // write a temp file, then rename

private:
    std::vector<ScoreEntry> e_;
};

std::string clean_initials(const std::string &s);

}  // namespace space
