// SPDX-License-Identifier: GPL-2.0-or-later

#include "sw43410brightness.h"

#include <cassert>
#include <chrono>
#include <iostream>

using namespace KWin;
using namespace std::chrono_literals;

namespace
{

void testManualOverrideCancelsPendingAndAnchorsLux()
{
    Sw43410Brightness policy;
    const auto t0 = Sw43410Brightness::Clock::now();

    // Initial sample schedules a 500ms initial transition.
    const auto initial = policy.update(100.0, t0);
    assert(!initial.brightness.has_value());
    assert(initial.deadline.has_value());

    // User manually changes brightness before the initial transition expires.
    policy.setManualPreference(100.0, 120);

    // At the same lux well after the old deadline, no pending transition should fire.
    const auto afterManual = policy.update(100.0, t0 + 5s);
    assert(!afterManual.brightness.has_value());
    assert(!afterManual.deadline.has_value());

    // A small lux fluctuation within the hysteresis band should not trigger a change.
    const auto smallChange = policy.update(130.0, t0 + 10s);
    assert(!smallChange.brightness.has_value());
    assert(!smallChange.deadline.has_value());

    // A large lux increase above the hysteresis band schedules a brightening transition.
    const auto bigBrighter = policy.update(500.0, t0 + 11s);
    assert(!bigBrighter.brightness.has_value());
    assert(bigBrighter.deadline.has_value());

    // Manual override during an active brightening transition cancels it too.
    policy.setManualPreference(500.0, 180);
    const auto afterSecondManual = policy.update(500.0, t0 + 20s);
    assert(!afterSecondManual.brightness.has_value());
    assert(!afterSecondManual.deadline.has_value());
}

void testSunlightCooldownLatch()
{
    Sw43410Brightness policy;
    using Action = Sw43410Brightness::SunlightAction;

    // Below 20000 lux does not enable sunlight enhancement.
    assert(policy.evaluateSunlight(15000.0) == Action::None);

    // Reaching 20000 lux requests enabling sunlight enhancement.
    assert(policy.evaluateSunlight(25000.0) == Action::Enable);
    policy.markSunlightActive(true);
    assert(policy.evaluateSunlight(25000.0) == Action::None);

    // After the 3-minute timer expires, high lux must NOT immediately re-enable it.
    policy.expireSunlight();
    assert(!policy.sunlightActive());
    assert(policy.sunlightExpired());
    assert(policy.evaluateSunlight(25000.0) == Action::None);
    assert(policy.evaluateSunlight(12000.0) == Action::None);

    // Dropping to <= 9000 lux clears the latch.
    assert(policy.evaluateSunlight(9000.0) == Action::None);
    assert(!policy.sunlightExpired());
    assert(policy.evaluateSunlight(25000.0) == Action::Enable);
    policy.markSunlightActive(true);

    // Dropping to <= 9000 lux while active requests disabling it.
    assert(policy.evaluateSunlight(8500.0) == Action::Disable);
    assert(!policy.sunlightActive());

    // Reset also clears the cooldown latch.
    assert(policy.evaluateSunlight(25000.0) == Action::Enable);
    policy.markSunlightActive(true);
    policy.expireSunlight();
    policy.reset();
    assert(!policy.sunlightExpired());
    assert(policy.evaluateSunlight(25000.0) == Action::Enable);
}

void testInvalidLuxResetsPolicy()
{
    Sw43410Brightness policy;
    const auto t0 = Sw43410Brightness::Clock::now();
    (void)policy.update(200.0, t0);
    const auto applied = policy.update(200.0, t0 + 1s);
    assert(applied.brightness.has_value());

    const auto invalid = policy.update(-5.0, t0 + 2s);
    assert(!invalid.brightness.has_value());
    assert(!invalid.deadline.has_value());

    // After reset, the next valid sample goes through Initial delay again.
    const auto reinit = policy.update(200.0, t0 + 3s);
    assert(!reinit.brightness.has_value());
    assert(reinit.deadline.has_value());
}

void testPanelLevelMapping()
{
    assert(Sw43410Brightness::panelLevel(0.0) == 1);
    assert(Sw43410Brightness::panelLevel(1.0) == 1023);
    assert(Sw43410Brightness::panelLevel(Sw43410Brightness::clampManualBrightness(1.0)) == 777);

    Sw43410Brightness policy;
    assert(!policy.preference().has_value());
    policy.setPreference(97.0, 171);
    const auto pref = policy.preference();
    assert(pref.has_value() && pref->first == 97.0 && pref->second == 171);
}

} // namespace

int main()
{
    testManualOverrideCancelsPendingAndAnchorsLux();
    testSunlightCooldownLatch();
    testInvalidLuxResetsPolicy();
    testPanelLevelMapping();
    std::cout << "All Sw43410Brightness tests passed\n";
    return 0;
}
