/*
 *  Rapfi, a Gomoku/Renju playing engine supporting piskvork protocol.
 *  Copyright (C) 2022  Rapfi developers
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "searchconfig.h"

#include "ab/tune.h"

#include <atomic>
#include <cstring>
#include <string>

namespace Search {

SearchConfig SearchCfg;
TimeConfig   TimeCfg;

namespace Tune {

    // Defined here rather than in the header: a mutable global in a header is easy to
    // duplicate accidentally, and this translation unit is already the home of the other
    // search-wide settings (SearchCfg, TimeCfg).
    std::atomic<int> values[KNOB_NB] = {};

    namespace {

        struct Entry
        {
            const char *name;
            Knob        knob;
        };

        // Order matters only for diagnostics; lookup is a linear scan over the table.
        constexpr Entry entries[] = {
            {"lmr", LMR},
            {"razor", RAZOR},
            {"futility", FUTILITY},
            {"aspiration", ASPIRATION},
            {"polred", POLICY_RED},
            {"lmp", LMP},
            {"hattack", H_ATTACK},
            {"hquiet", H_QUIET},
            {"hcounter", H_COUNTER},
            {"hbonus", H_BONUS},
            {"futslope", FUT_SLOPE},
            {"futbase", FUT_BASE},
            {"futshift", FUT_SHIFT},
            {"hcont1", H_CONT1},
            {"hcont2", H_CONT2},
            {"corr", CORR},
        };

        /// Restore the shipped tuning. Runs at static-init time through the lambda below.
        /// Each knob's identity comes from DefaultValues, because the shape knobs are
        /// absolute quantities whose identity is 0, not 100.
        void reset()
        {
            for (int i = 0; i < KNOB_NB; ++i)
                values[i].store(DefaultValues[i], std::memory_order_relaxed);
        }

        const bool initialised = []() {
            reset();
            return true;
        }();

    }  // namespace

    SetResult set(const char *name, int value) noexcept
    {
        if (!name)
            return SetResult::UnknownKnob;

        for (const Entry &e : entries)
            if (std::strcmp(e.name, name) == 0) {
                const Range &r = Ranges[e.knob];
                if (value < r.lo || value > r.hi)
                    return SetResult::OutOfRange;
                values[e.knob].store(value, std::memory_order_relaxed);
                return SetResult::Ok;
            }
        return SetResult::UnknownKnob;
    }

    std::string names()
    {
        std::string out;
        for (const Entry &e : entries) {
            if (!out.empty())
                out += ", ";
            out += e.name;
        }
        return out;
    }

    std::string describe()
    {
        std::string out;
        for (int i = 0; i < KNOB_NB; ++i) {
            const int pct = values[i].load(std::memory_order_relaxed);
            if (pct == DefaultValues[i])
                continue;
            if (!out.empty())
                out += ' ';
            out += knobName(Knob(i));
            out += '=';
            out += std::to_string(pct);
        }
        return out;
    }

    const char *knobName(Knob k) noexcept
    {
        for (const Entry &e : entries)
            if (e.knob == k)
                return e.name;
        return nullptr;
    }

}  // namespace Tune

}  // namespace Search
