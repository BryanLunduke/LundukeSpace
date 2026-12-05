// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "highscores.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace space {

std::string clean_initials(const std::string &s)
{
    std::string out;
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) out.push_back(char(std::toupper(u)));
        if (out.size() == 3) break;
    }
    while (out.size() < 3) out.push_back('A');
    return out;
}

HighScores HighScores::defaults()
{
    HighScores h;
    const char *names[kSize] = {"LDK", "VEC", "ORB", "ZAP", "SUN", "HEX", "GYR", "BOX", "ION", "DOT"};
    const long scores[kSize] = {15000, 12000, 10000, 8000, 6500, 5000, 4000, 3000, 2000, 1000};
    for (size_t i = 0; i < kSize; ++i) h.e_.push_back({names[i], scores[i], int(8 - i * 7 / 10)});
    return h;
}

bool HighScores::qualifies(long score) const
{
    if (score <= 0) return false;
    if (e_.size() < kSize) return true;
    return score > e_.back().score;
}

int HighScores::insert(ScoreEntry entry)
{
    if (!qualifies(entry.score)) return -1;
    entry.name = clean_initials(entry.name);
    auto it = std::upper_bound(e_.begin(), e_.end(), entry.score,
                               [](long s, const ScoreEntry &x) { return s > x.score; });
    const int rank = int(it - e_.begin());
    e_.insert(it, entry);
    if (e_.size() > kSize) e_.resize(kSize);
    return rank;
}

std::string HighScores::serialize() const
{
    std::ostringstream o;
    o << "LUNDUKE-SPACE-SCORES 1\n";
    for (const auto &e : e_) o << e.name << ' ' << e.score << ' ' << e.wave << '\n';
    return o.str();
}

HighScores HighScores::parse(const std::string &text, bool *ok)
{
    HighScores h;
    if (ok) *ok = false;
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line.rfind("LUNDUKE-SPACE-SCORES", 0) != 0) return h;
    int lines = 0;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        ++lines;
        std::istringstream ls(line);
        ScoreEntry e;
        std::string name;
        // A trailing mode letter from earlier builds is ignored.
        if (!(ls >> name >> e.score >> e.wave)) continue;
        if (e.score <= 0 || e.score > 999999999L || e.wave < 1 || e.wave > 9999) continue;
        e.name = clean_initials(name);
        h.e_.push_back(e);
    }
    std::stable_sort(h.e_.begin(), h.e_.end(), [](const ScoreEntry &a, const ScoreEntry &b) { return a.score > b.score; });
    if (h.e_.size() > kSize) h.e_.resize(kSize);
    // A good header with no good line after lines that were there is damage, not an empty table.
    if (ok) *ok = !(lines > 0 && h.e_.empty());
    return h;
}

bool HighScores::load(const std::string &path)
{
    // Paths are UTF-8; u8path keeps a non-ASCII profile folder working on
    // Windows even where the UTF-8 code page manifest is ignored.
    namespace fs = std::filesystem;
    const fs::path p = fs::u8path(path);
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec) return false;  // no file (or not a readable one): keep what we have
    bool ok = false;
    HighScores h;
    if (size <= kMaxFileBytes) {
        // Read at most the cap, so a file that grows under us cannot run away.
        std::ifstream f(p, std::ios::binary);
        if (!f) return false;
        std::string text(size_t(size), '\0');
        f.read(&text[0], std::streamsize(size));
        text.resize(size_t(f.gcount()));
        h = parse(text, &ok);
    }
    if (!ok) {
        // Damaged (cut off, garbage, far too big): set it aside as <name>.bad so
        // nothing is lost, and keep the table we already have (the defaults).
        fs::rename(p, fs::u8path(path + ".bad"), ec);
        return false;
    }
    *this = h;
    return true;
}

bool HighScores::save(const std::string &path) const
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path target = fs::u8path(path);
    if (target.has_parent_path()) fs::create_directories(target.parent_path(), ec);
    const fs::path tmp = fs::u8path(path + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << serialize();
        if (!f.flush()) return false;
    }
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

}  // namespace space
