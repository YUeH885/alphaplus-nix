// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace KWin
{

class Sw43410Brightness
{
public:
    using Clock = std::chrono::steady_clock;

    enum class SunlightAction {
        None,
        Enable,
        Disable,
    };

    struct Update {
        std::optional<double> brightness;
        std::optional<Clock::time_point> deadline;
    };

    Update update(double lux, Clock::time_point now)
    {
        if (!std::isfinite(lux) || lux < 0) {
            reset();
            return {};
        }

        const auto candidate = transitionFor(lux);
        if (!candidate) {
            m_pending.reset();
            return {};
        }
        if (!m_pending || (candidate->direction != Direction::Initial && *candidate != m_pending->transition)) {
            m_pending = Pending{*candidate, now + delayFor(*candidate)};
        }
        if (now < m_pending->deadline) {
            return {.brightness = std::nullopt, .deadline = m_pending->deadline};
        }

        m_pending.reset();
        m_lux = lux;
        m_highStep = candidate->highStep;
        const auto level = m_highStep ? highBrightnessLevels[m_highStep - 1] : normalIndex(lux);
        return {.brightness = normalizePanelLevel(panelLevels[level]), .deadline = std::nullopt};
    }

    SunlightAction evaluateSunlight(double lux)
    {
        if (!std::isfinite(lux) || lux < 0) {
            return SunlightAction::None;
        }
        if (lux <= 9000) {
            m_sunlightExpired = false;
            if (m_sunlightActive) {
                m_sunlightActive = false;
                return SunlightAction::Disable;
            }
            return SunlightAction::None;
        }
        if (lux >= 20000 && !m_sunlightActive && !m_sunlightExpired) {
            return SunlightAction::Enable;
        }
        return SunlightAction::None;
    }

    void markSunlightActive(bool active)
    {
        m_sunlightActive = active;
    }

    void expireSunlight()
    {
        m_sunlightActive = false;
        m_sunlightExpired = true;
    }

    bool sunlightActive() const { return m_sunlightActive; }
    bool sunlightExpired() const { return m_sunlightExpired; }

    void reset()
    {
        m_lux.reset();
        cancelTransition();
        m_highStep = 0;
        m_sunlightActive = false;
        m_sunlightExpired = false;
    }

    void cancelTransition()
    {
        m_pending.reset();
    }

    void setPreference(double lux, int index)
    {
        if (lux >= 0 && std::isfinite(lux) && index >= 10 && index <= 255) {
            m_preference = Preference{lux, index, stockIndex(lux)};
        }
    }

    std::optional<std::pair<double, int>> preference() const
    {
        if (!m_preference) {
            return std::nullopt;
        }
        return std::pair{m_preference->lux, m_preference->index};
    }

    void setManualPreference(double lux, int index)
    {
        if (lux < 0 || !std::isfinite(lux) || index < 10 || index > 255) {
            return;
        }
        setPreference(lux, index);
        cancelTransition();
        m_lux = lux;
        m_highStep = 0;
    }

    static std::uint32_t panelLevel(double brightness)
    {
        return static_cast<std::uint32_t>(std::lround(std::lerp(1.0, 1023.0, std::clamp(brightness, 0.0, 1.0))));
    }

    static int preferenceIndex(double brightness)
    {
        const int level = static_cast<int>(panelLevel(brightness));
        const auto end = panelLevels.begin() + 256;
        const auto first = panelLevels.begin() + 10;
        const auto pos = std::lower_bound(first, end, level);
        if (pos == end) {
            return 255;
        }
        if (pos != first && level - *(pos - 1) < *pos - level) {
            return pos - panelLevels.begin() - 1;
        }
        return pos - panelLevels.begin();
    }

    static double clampManualBrightness(double brightness)
    {
        return std::clamp(brightness, normalizePanelLevel(panelLevels[10]), normalizePanelLevel(panelLevels[255]));
    }

private:
    static double normalizePanelLevel(int level)
    {
        // PowerDevil maps the internal display's normalized range to 1-1023.
        return (level - 1) / 1022.0;
    }
    enum class Direction {
        Initial,
        Brighter,
        Darker,
    };

    struct Transition {
        Direction direction;
        std::size_t highStep;

        bool operator==(const Transition &) const = default;
    };

    struct Pending {
        Transition transition;
        Clock::time_point deadline;
    };

    struct Preference {
        double lux;
        int index;
        int stockIndex;
    };

    template<std::size_t N>
    class MonotoneSpline
    {
    public:
        MonotoneSpline(const std::array<double, N> &x, const std::array<double, N> &y)
            : m_x(x)
            , m_y(y)
        {
            std::array<double, N - 1> secants;
            for (std::size_t i = 0; i < secants.size(); ++i) {
                secants[i] = (y[i + 1] - y[i]) / (x[i + 1] - x[i]);
            }
            m_slopes.front() = secants.front();
            m_slopes.back() = secants.back();
            for (std::size_t i = 1; i < N - 1; ++i) {
                m_slopes[i] = (secants[i - 1] + secants[i]) / 2;
            }
            for (std::size_t i = 0; i < secants.size(); ++i) {
                const double limit = 3 * secants[i];
                const double magnitude = std::hypot(m_slopes[i], m_slopes[i + 1]);
                if (magnitude > limit) {
                    m_slopes[i] *= limit / magnitude;
                    m_slopes[i + 1] *= limit / magnitude;
                }
            }
        }

        double sample(double x) const
        {
            if (x <= m_x.front()) {
                return m_y.front();
            }
            if (x >= m_x.back()) {
                return m_y.back();
            }
            const auto i = std::upper_bound(m_x.begin(), m_x.end(), x) - m_x.begin() - 1;
            const double width = m_x[i + 1] - m_x[i];
            const double t = (x - m_x[i]) / width;
            const double u = 1 - t;
            return u * u * ((1 + 2 * t) * m_y[i] + t * width * m_slopes[i])
                + t * t * ((1 + 2 * u) * m_y[i + 1] - u * width * m_slopes[i + 1]);
        }

    private:
        const std::array<double, N> &m_x;
        const std::array<double, N> &m_y;
        std::array<double, N> m_slopes;
    };

    std::optional<Transition> transitionFor(double lux) const
    {
        const std::size_t brighterStep = std::upper_bound(highBrighteningLux.begin(), highBrighteningLux.end(), lux) - highBrighteningLux.begin();
        if (!m_lux) {
            return Transition{Direction::Initial, brighterStep};
        }
        if (brighterStep > m_highStep) {
            return Transition{Direction::Brighter, brighterStep};
        }
        if (m_highStep) {
            const std::size_t darkerStep = std::upper_bound(highDarkeningLux.begin(), highDarkeningLux.end(), lux) - highDarkeningLux.begin();
            if (darkerStep < m_highStep) {
                return Transition{Direction::Darker, darkerStep};
            }
            return std::nullopt;
        }

        const std::size_t band = std::upper_bound(ambientBands.begin(), ambientBands.end(), *m_lux) - ambientBands.begin();
        const double brighter = *m_lux == 0 ? brighterFactors[band] - 1 : *m_lux * brighterFactors[band];
        if (lux > std::min(brighter, highBrighteningLux.front() - 1)) {
            return Transition{Direction::Brighter, 0};
        }
        if (lux < *m_lux * (band == ambientBands.size() ? 0.10 : 0.05)) {
            return Transition{Direction::Darker, 0};
        }
        return std::nullopt;
    }

    std::chrono::milliseconds delayFor(const Transition &transition) const
    {
        using namespace std::chrono_literals;
        switch (transition.direction) {
        case Direction::Initial:
            return 500ms;
        case Direction::Brighter:
            return transition.highStep ? 2300ms : 2000ms;
        case Direction::Darker:
            return m_highStep ? 3300ms : 3000ms;
        }
        return 0ms;
    }

    static int stockIndex(double lux)
    {
        static const MonotoneSpline luxSpline{ambientLux, ambientNits};
        static const MonotoneSpline nitsSpline{panelNits, panelIndices};
        const double index = nitsSpline.sample(luxSpline.sample(lux));
        return std::lround((index - 10) * 255 / 245);
    }

    int normalIndex(double lux) const
    {
        constexpr int minimum = 10;
        constexpr int stockFloor = 35;
        constexpr int maximum = 255;
        const int index = stockIndex(lux);
        if (!m_preference) {
            return std::max(index, stockFloor);
        }
        const auto [anchorLux, anchorIndex, baseIndex] = *m_preference;
        const double scale = lux < anchorLux || baseIndex == maximum
            ? double(anchorIndex - minimum) / (baseIndex - minimum)
            : double(maximum - anchorIndex) / (maximum - baseIndex);
        return std::clamp(int(anchorIndex + (index - baseIndex) * scale), std::min(anchorIndex, stockFloor), maximum);
    }

    // These are the Android 12 product overlays and the SW43410 MP brightness
    // table from the LM-G820N factory device tree.
    static constexpr std::array<double, 10> ambientLux{0, 1, 8, 47, 85, 181, 364, 758, 1616, 3500};
    static constexpr std::array<double, 10> ambientNits{8.7, 29.1, 34.6, 78.8, 95.3, 108.2, 132.8, 168.1, 242.5, 387.2};
    static constexpr std::array<double, 11> panelNits{3.5, 8.7, 29.1, 34.6, 78.8, 95.3, 108.2, 132.8, 168.1, 242.5, 387.2};
    static constexpr std::array<double, 11> panelIndices{10, 35, 44, 82, 124, 134, 144, 160, 175, 207, 255};
    static constexpr std::array<double, 6> ambientBands{10, 20, 30, 40, 50, 1000};
    static constexpr std::array<double, 7> brighterFactors{6, 5, 4, 3, 2, 1.5, 1.5};
    static constexpr std::array<double, 6> highBrighteningLux{4000, 5000, 10000, 20000, 32000, 42000};
    static constexpr std::array<double, 6> highDarkeningLux{3500, 4200, 9000, 18000, 30000, 40000};
    static constexpr std::array<int, 6> highBrightnessLevels{286, 302, 320, 333, 346, 365};
    static constexpr std::array<std::uint16_t, 366> panelLevels{
        1, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
        8, 8, 9, 9, 9, 10, 10, 11, 11, 11, 12, 12,
        13, 13, 13, 14, 14, 15, 15, 15, 16, 16, 17, 17,
        18, 18, 18, 19, 19, 20, 20, 20, 21, 21, 22, 22,
        23, 23, 23, 24, 24, 25, 25, 25, 26, 26, 27, 27,
        28, 28, 30, 31, 33, 34, 36, 38, 39, 41, 42, 44,
        46, 47, 49, 50, 52, 54, 55, 57, 58, 60, 62, 63,
        65, 67, 68, 70, 72, 73, 75, 77, 78, 80, 82, 83,
        85, 87, 88, 90, 92, 93, 95, 97, 98, 100, 102, 103,
        105, 108, 111, 114, 117, 119, 122, 125, 128, 131, 134, 137,
        140, 143, 145, 148, 151, 154, 157, 160, 163, 166, 168, 171,
        174, 177, 180, 183, 186, 189, 192, 195, 198, 201, 204, 207,
        210, 213, 216, 219, 222, 225, 228, 231, 234, 237, 240, 243,
        246, 249, 252, 255, 259, 264, 268, 273, 277, 281, 286, 290,
        295, 299, 303, 308, 312, 317, 321, 325, 330, 334, 339, 343,
        347, 352, 356, 361, 365, 369, 374, 378, 382, 387, 391, 396,
        400, 404, 409, 413, 418, 422, 426, 431, 435, 440, 444, 448,
        453, 457, 462, 466, 472, 478, 485, 491, 497, 503, 510, 516,
        522, 528, 534, 541, 547, 553, 559, 566, 572, 578, 584, 590,
        597, 603, 609, 615, 622, 628, 635, 642, 649, 655, 662, 669,
        676, 682, 689, 696, 703, 709, 716, 723, 730, 736, 743, 750,
        757, 763, 770, 777, 777, 777, 777, 777, 777, 777, 777, 778,
        778, 778, 778, 778, 778, 778, 778, 778, 778, 778, 778, 778,
        778, 778, 778, 779, 779, 779, 779, 779, 779, 779, 779, 780,
        782, 783, 784, 785, 787, 788, 789, 792, 795, 797, 800, 803,
        806, 808, 811, 813, 815, 817, 818, 820, 822, 824, 826, 828,
        829, 831, 833, 835, 837, 839, 840, 842, 844, 848, 852, 855,
        859, 863, 867, 870, 874, 878, 882, 885, 889, 893, 898, 902,
        907, 911, 916, 920, 925, 929, 934, 938, 943, 947, 952, 956,
        959, 963, 967, 971, 974, 978, 982, 986, 989, 993, 997, 1001,
        1004, 1008, 1012, 1016, 1019, 1023,
    };

    std::optional<double> m_lux;
    std::optional<Pending> m_pending;
    std::optional<Preference> m_preference;
    std::size_t m_highStep = 0;
    bool m_sunlightActive = false;
    bool m_sunlightExpired = false;
};

} // namespace KWin
