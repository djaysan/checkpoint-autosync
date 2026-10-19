/* Host test for the Activity Log accumulation (3ds/include/playlog.hpp). */

#include "playlog.hpp"
#include <cassert>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace {
    constexpr uint64_t GAME  = 0x0004000000055D00ULL;
    constexpr uint64_t OTHER = 0x00040000001A6C00ULL;

    struct Event {
        uint64_t id;
        uint32_t type;
        uint32_t minutes;
    };

    // Feeds the events in order, encoded as the log stores them.
    std::unordered_map<uint64_t, PlayLog::Stats> replay(const std::vector<Event>& events)
    {
        std::unordered_map<uint64_t, PlayLog::Stats> log;
        for (const Event& e : events) {
            const uint32_t entry[3] = {(uint32_t)(e.id >> 32), (uint32_t)e.id, (e.minutes << 4) | e.type};
            PlayLog::add(log, entry);
        }
        return log;
    }
}

int main()
{
    // Sessions: launch -> exit, and a suspend / resume pair inside one launch.
    {
        auto log = replay({{GAME, 0, 1000}, {GAME, 5, 1010}, {GAME, 4, 1100}, {GAME, 1, 1130}, {OTHER, 0, 1200}, {OTHER, 1, 1201}});
        assert(log[GAME].last == 1130);
        assert(log[GAME].total == 10 + 30);
        assert(log[OTHER].total == 1 && log[OTHER].last == 1201);
    }

    // Last played is the latest event in log order, not the largest stamp: a
    // clock moved back from 2036 to 2026 must not keep reporting 2036.
    {
        const uint32_t y2036 = 19357440, y2026 = 14093054;
        auto log = replay({{GAME, 0, y2036}, {GAME, 1, y2036 + 30}, {GAME, 0, y2026}, {GAME, 1, y2026 + 10}});
        assert(log[GAME].last == y2026 + 10);
        assert(log[GAME].total == 40);
    }

    // Applet events (2, 3, 6, 7) and the title-less ones (8 to 12) count for
    // nothing; a close with no open adds nothing; a close stamped before its
    // open (the clock changed mid-session) adds 0.
    {
        auto log = replay({{GAME, 2, 500}, {GAME, 3, 600}, {GAME, 6, 700}, {GAME, 7, 800}, {GAME, 8, 900}, {GAME, 10, 950}, {GAME, 12, 990}});
        assert(log.find(GAME) == log.end());
        log = replay({{GAME, 1, 50}, {GAME, 0, 100}, {GAME, 1, 90}});
        assert(log[GAME].total == 0 && log[GAME].last == 90);
    }

    // Sleep and clock changes are not play: a lid close pauses the open
    // session and a lid open resumes it; the old/new time pair of a clock
    // change does the same; a shutdown ends the session for good.
    {
        auto log = replay({{GAME, 0, 1000}, {0, 8, 1010}, {0, 9, 5000}, {GAME, 1, 5020}});
        assert(log[GAME].total == 10 + 20);
        assert(log[GAME].last == 5020);
        log = replay({{GAME, 0, 1000}, {0, 11, 1005}, {0, 12, 9000000}, {GAME, 1, 9000030}});
        assert(log[GAME].total == 5 + 30);
        log = replay({{GAME, 0, 1000}, {0, 10, 1060}, {0, 9, 2000}, {GAME, 0, 3000}, {GAME, 1, 3010}});
        assert(log[GAME].total == 60 + 10);
        // A lid close with nothing open creates no entry and resumes nothing.
        log = replay({{0, 8, 10}, {0, 9, 20}});
        assert(log.empty());
    }

    // A session counts at most 5 hours: a console left on is not a marathon.
    {
        auto log = replay({{GAME, 0, 1000}, {GAME, 1, 1000 + 600}, {GAME, 0, 2000}, {GAME, 1, 2090}});
        assert(log[GAME].total == 300 + 90);
    }

    // The title id is read high word first.
    {
        auto log = replay({{GAME, 0, 1}});
        assert(log.count(GAME) == 1);
    }

    return 0;
}
