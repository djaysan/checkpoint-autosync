/*
 *   This file is part of Checkpoint
 *   Copyright (C) 2017-2026 Bernardo Giordano, FlagBrew
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program.  If not, see <http://www.gnu.org/licenses/>.
 *
 *   Additional Terms 7.b and 7.c of GPLv3 apply to this file:
 *       * Requiring preservation of specified reasonable legal notices or
 *         author attributions in that material or in the Appropriate Legal
 *         Notices displayed by works containing it.
 *       * Prohibiting misrepresentation of the origin of that material,
 *         or requiring that modified versions of such material be marked in
 *         reasonable ways as different from the original version.
 */

#ifndef PLAYLOG_HPP
#define PLAYLOG_HPP

#include <cstdint>
#include <unordered_map>

// The Activity Log accumulation behind title_last_played / title_play_time,
// kept free of libctru so tests/playlog-test.cpp can pin it down on the host.
namespace PlayLog {
    struct Stats {
        uint32_t last  = 0; // the title's latest event in log order, minutes since 2000
        uint32_t total = 0; // minutes across its closed sessions
        uint32_t open  = 0; // when the session a close ends began
        bool isOpen    = false;
        bool paused    = false; // session cut by a lid close or a clock change
    };

    // One entry: u32 title id high, u32 low, u32 info, where info & 0xF is the
    // event (libctru's PtmPlayEventType) and info >> 4 the console-clock
    // minutes since 2000-01-01. Applications only: a launch (0) or a resume
    // (4) opens a session, an exit (1) or a suspend (5) closes it; applet
    // events are left out. The title-less events cut every open session, so
    // neither sleep nor a clock change counts as play: a lid close (8) or the
    // old time of a clock change (11) pauses it, a lid open (9) or the new
    // time (12) resumes it, a shutdown (10) ends it. Fed oldest first, so
    // `last` ends as the latest event: not the largest stamp, which a clock
    // moved back would leave at the old future date for good.
    // ponytail: a session counts at most 5 hours, so a console left on, lid
    // open, on a game's menu is not a marathon; longer real sessions undercount.
    constexpr uint32_t MAX_SESSION = 5 * 60;

    inline uint32_t session(uint32_t from, uint32_t to)
    {
        const uint32_t m = to >= from ? to - from : 0;
        return m < MAX_SESSION ? m : MAX_SESSION;
    }

    inline void add(std::unordered_map<uint64_t, Stats>& log, const uint32_t* entry)
    {
        const uint32_t type = entry[2] & 0xF;
        const uint32_t at   = entry[2] >> 4;
        if (type == 8 || type == 10 || type == 11) {
            // ponytail: walks every title per event; the map holds a few dozen.
            for (auto& [id, stats] : log) {
                if (stats.isOpen) {
                    stats.total += session(stats.open, at);
                    stats.isOpen = false;
                    stats.paused = type != 10;
                }
                else if (type == 10) {
                    stats.paused = false;
                }
            }
            return;
        }
        if (type == 9 || type == 12) {
            for (auto& [id, stats] : log) {
                if (stats.paused) {
                    stats.open   = at;
                    stats.isOpen = true;
                    stats.paused = false;
                }
            }
            return;
        }
        if (type != 0 && type != 1 && type != 4 && type != 5) {
            return;
        }
        Stats& stats = log[((uint64_t)entry[0] << 32) | entry[1]];
        stats.last   = at;
        if (type == 0 || type == 4) {
            stats.open   = at;
            stats.isOpen = true;
        }
        else if (stats.isOpen) {
            stats.total += session(stats.open, at);
            stats.isOpen = false;
        }
        stats.paused = false;
    }
}

#endif
