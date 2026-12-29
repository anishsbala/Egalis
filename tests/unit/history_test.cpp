#include "history.hpp"

#include <gtest/gtest.h>

namespace egalis::raft::history {
namespace {
constexpr Group g{1};
const Request put{1, 1, kv::Put{"k", ""}};
const Request get{2, 1, kv::Get{"k"}};
const Request update{1, 2, kv::Put{"k", "v"}};
const Request create{1, 3, kv::CompareAndSwap{"k", std::nullopt, ""}};
Attempt done(Request r, unsigned start, unsigned end, kv::Result result) {
  return {g, r, start, end, Outcome::completed, result};
}
const auto write = done(put, 1, 2, kv::PutResult{});
const auto absent = done(get, 3, 4, kv::GetResult{std::nullopt});
const auto empty = done(get, 3, 4, kv::GetResult{""});

TEST(History, OrderedReadDistinguishesMissingEmptyAndWrongResultType) {
  EXPECT_EQ(check({empty, write}), Verdict::valid);
  EXPECT_EQ(check({write, absent}), Verdict::invalid);
  EXPECT_EQ(check({empty}), Verdict::invalid);
  EXPECT_EQ(check({done(put, 1, 2, kv::GetResult{""})}), Verdict::invalid);
  EXPECT_EQ(check({done(put, 1, 5, kv::PutResult{}), absent}), Verdict::valid);
}

TEST(History, ConcurrentCasAndObservedValueOnBothPaths) {
  auto second = create;
  second.client++;
  auto win = done(create, 1, 5, kv::CasResult{true, std::nullopt});
  EXPECT_EQ(check({win, done(second, 2, 4, kv::CasResult{true, std::nullopt})}), Verdict::invalid);
  EXPECT_EQ(check({win, done(second, 2, 4, kv::CasResult{false, ""})}), Verdict::valid);
  EXPECT_EQ(check({write, done(create, 3, 4, kv::CasResult{false, "v"})}), Verdict::invalid);
  EXPECT_EQ(check({done(create, 1, 2, kv::CasResult{true, ""})}), Verdict::invalid);
}

TEST(History, PendingUnknownAndPreAdmission) {
  Attempt pending{g, put, 1, {}, Outcome::pending, {}};
  Attempt timeout{g, put, 1, 2, Outcome::unknown, {}};
  Attempt rejected{g, put, 1, 2, Outcome::rejected, {}};
  EXPECT_EQ(check({pending, empty}), Verdict::valid);
  EXPECT_EQ(check({pending, absent}), Verdict::valid);
  EXPECT_EQ(check({timeout, absent, done({2, 2, get.command}, 5, 6, kv::GetResult{""})}), Verdict::valid);
  EXPECT_EQ(check({rejected, empty, done(put, 5, 6, kv::PutResult{})}), Verdict::invalid);
  EXPECT_EQ(check({timeout, empty, done(put, 5, 6, kv::PutResult{})}), Verdict::valid);
}

TEST(History, RetryKeepsOriginalResultAndCannotReapply) {
  Attempt timeout{g, create, 1, 2, Outcome::unknown, {}};
  auto overwrite = done(update, 5, 6, kv::PutResult{});
  auto retry = done(create, 7, 8, kv::CasResult{true, std::nullopt});
  EXPECT_EQ(check({timeout, empty, overwrite, retry}), Verdict::valid);
  EXPECT_EQ(check({timeout, empty, overwrite, done(create, 7, 8, kv::CasResult{false, "v"})}),
            Verdict::invalid);
  EXPECT_EQ(check({write, overwrite, done(put, 7, 8, kv::PutResult{}),
                   done(get, 9, 10, kv::GetResult{""})}), Verdict::invalid);
  EXPECT_EQ(check({absent, overwrite, done(get, 7, 8, kv::GetResult{"v"})}), Verdict::invalid);
  EXPECT_EQ(check({write, absent, done(put, 5, 6, kv::PutResult{})}), Verdict::invalid);
}

TEST(History, ValidateBeforePartitioning) {
  auto other = done({1, 1, kv::Put{"other", "x"}}, 3, 4, kv::PutResult{});
  EXPECT_EQ(check({write, other}), Verdict::invalid);
  other.group = Group{2};
  EXPECT_EQ(check({write, other}), Verdict::valid);
  EXPECT_EQ(check({write, done({1, 2, kv::Get{"other"}}, 3, 4, kv::GetResult{std::nullopt})}),
            Verdict::valid);
  EXPECT_EQ(check({done(get, 5, 4, kv::GetResult{""})}), Verdict::invalid);
  EXPECT_EQ(check({write, write}), Verdict::invalid);
  EXPECT_EQ(check({{g, get, 1, 2, Outcome::completed, {}}}), Verdict::invalid);
}

TEST(History, KeyCapacityCountsLastPossiblePendingInvocation) {
  std::vector<Attempt> calls;
  for (unsigned i = 1; i <= 64; ++i) {
    calls.push_back(done({1, i, get.command}, i * 2, i * 2 + 1, kv::GetResult{std::nullopt}));
  }
  EXPECT_EQ(check(calls), Verdict::valid);
  calls.push_back({g, get, std::numeric_limits<std::uint64_t>::max(), {}, Outcome::pending, {}});
  EXPECT_EQ(check(calls), Verdict::unknown);
}

TEST(History, ExhaustionIsInconclusive) {
  EXPECT_EQ(check({write, empty}, 1), Verdict::unknown);
  EXPECT_EQ(check({write, empty}, 2), Verdict::valid);
}
}  // namespace
}  // namespace egalis::raft::history
