// SPDX-License-Identifier: GPL-3.0-or-later
// High-score table.
#include "check.hpp"
#include "highscores.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace space;

TEST(defaults_are_sorted_and_full)
{
    const HighScores h = HighScores::defaults();
    CHECK(h.entries().size() == HighScores::kSize);
    for (size_t i = 1; i < h.entries().size(); ++i) CHECK(h.entries()[i - 1].score >= h.entries()[i].score);
}

TEST(insert_ranks_and_trims)
{
    HighScores h = HighScores::defaults();
    CHECK(!h.qualifies(500));
    CHECK(!h.qualifies(1000));  // ties with last place do not knock it out
    CHECK(h.qualifies(1001));
    CHECK(h.insert({"abc", 20000, 9, 'L'}) == 0);
    CHECK(h.entries()[0].name == "ABC");
    CHECK(h.entries().size() == HighScores::kSize);
    CHECK(h.entries().back().score == 2000);
    CHECK(h.insert({"TIE", 12000, 5, 'S'}) == 3);  // below the existing 12000
    CHECK(h.entries()[2].name == "VEC");
    CHECK(h.insert({"LOW", 10, 1, 'S'}) == -1);
}

TEST(empty_table_takes_any_positive_score)
{
    HighScores h;
    CHECK(h.qualifies(1));
    CHECK(!h.qualifies(0));
    CHECK(h.insert({"X", 5, 1, 'S'}) == 0);
    CHECK(h.entries()[0].name == "XAA");
}

TEST(round_trip_and_bad_lines)
{
    HighScores h = HighScores::defaults();
    h.insert({"NEW", 99999, 12, 'L'});
    const HighScores back = HighScores::parse(h.serialize());
    CHECK(back.entries().size() == h.entries().size());
    CHECK(back.entries()[0].name == "NEW" && back.entries()[0].mode == 'L' && back.entries()[0].wave == 12);
    const HighScores junk = HighScores::parse("LUNDUKE-SPACE-SCORES 1\nAAA 100 2 S\ngarbage\nBBB -5 1 S\nCCC 300 1 L\nDDD 99 0 S\n");
    CHECK(junk.entries().size() == 2);
    CHECK(junk.entries()[0].name == "CCC");
    CHECK(HighScores::parse("not a score file\nAAA 1 1 S\n").entries().empty());
}

TEST(save_and_load_file)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-scores";
    fs::remove_all(dir);
    const std::string path = (dir / "sub" / "highscores.txt").string();
    HighScores h = HighScores::defaults();
    h.insert({"SAV", 50000, 7, 'S'});
    CHECK(h.save(path));
    CHECK(h.save(path));  // replacing an existing file works too
    HighScores l;
    CHECK(l.load(path));
    CHECK(l.best() == 50000);
    CHECK(!fs::exists(path + ".tmp"));
    HighScores missing;
    CHECK(!missing.load((dir / "nope.txt").string()));
    fs::remove_all(dir);
}

TEST(initials_cleanup)
{
    CHECK(clean_initials("ab") == "ABA");
    CHECK(clean_initials("a-b*c-d") == "ABC");
    CHECK(clean_initials("") == "AAA");
}

TEST_MAIN()
