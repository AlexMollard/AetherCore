#include <doctest/doctest.h>

#include <vector>

#include "utils/LogRingBuffer.hpp"

using namespace aether;

TEST_CASE("LogRingBuffer preserves order and assigns increasing seq") {
    LogRingBuffer buf;
    buf.Push(LogLevel::Info, "Cat", "first");
    buf.Push(LogLevel::Warn, "Cat", "second");

    std::vector<LogRingBuffer::Record> out;
    buf.Snapshot(out);
    REQUIRE(out.size() == 2);
    CHECK(out[0].message == "first");
    CHECK(out[1].message == "second");
    CHECK(out[1].seq == out[0].seq + 1);
    CHECK(out[1].level == LogLevel::Warn);
    CHECK(out[0].category == "Cat");
}

TEST_CASE("LogRingBuffer evicts the oldest records past capacity") {
    LogRingBuffer buf;
    const std::size_t cap = buf.Capacity();
    for (std::size_t i = 0; i < cap + 50; ++i) {
        buf.Push(LogLevel::Info, "C", "m");
    }

    std::vector<LogRingBuffer::Record> out;
    buf.Snapshot(out);
    CHECK(out.size() == cap);
    CHECK(out.front().seq == 50); // first 50 evicted; seq never reused
    CHECK(out.back().seq == cap + 49);
}

TEST_CASE("LogRingBuffer finds the newest wanted record") {
    LogRingBuffer buf;
    const auto atLeast = [](LogLevel level) { return [level](const LogRingBuffer::Record& r) { return r.level >= level; }; };
    CHECK_FALSE(buf.Newest(atLeast(LogLevel::Verbose)).has_value());
    buf.Push(LogLevel::Warn, "C", "old warning");
    buf.Push(LogLevel::Info, "C", "news");
    buf.Push(LogLevel::Verbose, "C", "chatter");

    REQUIRE(buf.Newest(atLeast(LogLevel::Info)).has_value());
    CHECK(buf.Newest(atLeast(LogLevel::Info))->message == "news");
    CHECK(buf.Newest(atLeast(LogLevel::Warn))->message == "old warning");
    CHECK_FALSE(buf.Newest(atLeast(LogLevel::Error)).has_value());
}

TEST_CASE("LogRingBuffer Clear empties the buffer") {
    LogRingBuffer buf;
    buf.Push(LogLevel::Info, "C", "m");
    buf.Clear();

    std::vector<LogRingBuffer::Record> out;
    buf.Snapshot(out);
    CHECK(out.empty());
}

TEST_CASE("StackRepeats folds the same message, showing the latest") {
    using R = LogRingBuffer::Record;
    const std::vector<R> in = {
        {LogLevel::Info, "A", "one", "", 0, "", 1},
        {LogLevel::Info, "A", "one", "", 0, "", 2},
        {LogLevel::Warn, "A", "one", "", 0, "", 3},
        {LogLevel::Info, "B", "one", "", 0, "", 4},
        {LogLevel::Info, "B", "two", "", 0, "", 5},
        {LogLevel::Info, "A", "one", "", 0, "", 6},
    };
    const auto out = StackRepeats(in);
    REQUIRE(out.size() == 4);
    CHECK(out[0].count == 3);
    CHECK(out[0].record.seq == 6);
    CHECK(out[0].firstSeq == 1);
    CHECK(out[1].record.level == LogLevel::Warn);
    CHECK(out[2].record.category == "B");
    CHECK(out[3].record.message == "two");
}

TEST_CASE("StackRepeats folds information that differs only in its numbers, and no problem that does") {
    using R = LogRingBuffer::Record;
    const auto both = [](LogLevel level, const char* a, const char* b) {
        return StackRepeats(std::vector<R>{{level, "R", a, "", 0, "", 1}, {level, "R", b, "", 0, "", 2}}).size();
    };
    CHECK(both(LogLevel::Info, "heap 23 ranges, 265.2 MB", "heap 128 ranges, 3.7 MB") == 1);
    CHECK(both(LogLevel::Info, "slot 1", "slot") == 2);
    CHECK(both(LogLevel::Info, "slot 1a", "slot 1b") == 2);
    CHECK(both(LogLevel::Error, "line 10 is wrong", "line 20 is wrong") == 2);
    CHECK(both(LogLevel::Warn, "line 10", "line 10") == 1);
}

TEST_CASE("StackRepeats leaves far apart repeats where they happened") {
    std::vector<LogRingBuffer::Record> in = {{LogLevel::Info, "A", "start", "", 0, "", 1}};
    for (const char* other: {"a", "b", "c", "d", "e", "f", "g", "h"}) {
        in.push_back({LogLevel::Info, "A", other, "", 0, "", in.size() + 1});
    }
    in.push_back({LogLevel::Info, "A", "start", "", 0, "", in.size() + 1});
    CHECK(StackRepeats(in).size() == 10);
    CHECK(StackRepeats({}).empty());
}
