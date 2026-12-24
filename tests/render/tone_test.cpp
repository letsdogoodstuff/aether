// From light to the screen: the tone curve against what Unreal shows by default, and the shader against its CPU copy.
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <string_view>

#include "gpu.h"
#include "metering.h"

using namespace test;

namespace {

// Glowing cards and what Unreal 5.8.4 showed for them, as 8-bit sRGB: by tests/render/tone_reference.py --cpp from
// references/unreal_cards.json, which says how they were made.
struct Point {
    const char* color;
    int stops;  // of the strongest channel from 0.18
    std::array<float, 3> light;
    std::array<double, 3> shown;
};
constexpr Point kPoints[] = {
    {"grey", -8, {0.000703125f, 0.000703125f, 0.000703125f}, {0.2, 0.2, 0.2}},
    {"grey", -7, {0.00140625f, 0.00140625f, 0.00140625f}, {0.7, 0.7, 0.7}},
    {"grey", -6, {0.0028125f, 0.0028125f, 0.0028125f}, {2.1, 2.1, 2.1}},
    {"grey", -5, {0.005625f, 0.005625f, 0.005625f}, {6.8, 6.7, 6.8}},
    {"grey", -4, {0.01125f, 0.01125f, 0.01125f}, {19.3, 19.3, 19.3}},
    {"grey", -3, {0.0225f, 0.0225f, 0.0225f}, {39.6, 39.7, 39.7}},
    {"grey", -2, {0.045f, 0.045f, 0.045f}, {71.8, 72.1, 72.1}},
    {"grey", -1, {0.09f, 0.09f, 0.09f}, {117.7, 117.7, 117.7}},
    {"grey", 0, {0.18f, 0.18f, 0.18f}, {170.0, 170.0, 170.0}},
    {"grey", 1, {0.36f, 0.36f, 0.36f}, {208.4, 208.4, 208.4}},
    {"grey", 2, {0.72f, 0.72f, 0.72f}, {231.6, 231.6, 231.6}},
    {"grey", 3, {1.44f, 1.44f, 1.44f}, {244.6, 244.6, 244.6}},
    {"grey", 4, {2.88f, 2.88f, 2.88f}, {251.8, 251.8, 251.8}},
    {"grey", 5, {5.76f, 5.76f, 5.76f}, {255.0, 255.0, 255.0}},
    {"grey", 6, {11.52f, 11.52f, 11.52f}, {255.0, 255.0, 255.0}},
    {"grey", 7, {23.04f, 23.04f, 23.04f}, {255.0, 255.0, 255.0}},
    {"red", -5, {0.005625f, 0, 0}, {8.1, 0.0, 0.0}},
    {"red", -3, {0.0225f, 0, 0}, {35.3, 0.0, 0.0}},
    {"red", -1, {0.09f, 0, 0}, {96.3, 0.0, 0.1}},
    {"red", 0, {0.18f, 0, 0}, {148.7, 0.0, 0.6}},
    {"red", 1, {0.36f, 0, 0}, {211.3, 0.0, 3.7}},
    {"red", 2, {0.72f, 0, 0}, {255.0, 33.9, 14.1}},
    {"red", 3, {1.44f, 0, 0}, {255.0, 75.6, 19.3}},
    {"red", 4, {2.88f, 0, 0}, {255.0, 118.3, 20.0}},
    {"red", 5, {5.76f, 0, 0}, {255.0, 180.3, 60.0}},
    {"red", 6, {11.52f, 0, 0}, {255.0, 219.0, 116.7}},
    {"green", -5, {0, 0.005625f, 0}, {0.0, 6.4, 0.0}},
    {"green", -3, {0, 0.0225f, 0}, {0.0, 38.7, 0.0}},
    {"green", -1, {0, 0.09f, 0}, {0.0, 114.1, 0.0}},
    {"green", 0, {0, 0.18f, 0}, {0.0, 170.2, 0.0}},
    {"green", 1, {0, 0.36f, 0}, {0.0, 217.4, 0.0}},
    {"green", 2, {0, 0.72f, 0}, {51.2, 245.3, 16.4}},
    {"green", 3, {0, 1.44f, 0}, {156.8, 255.0, 92.8}},
    {"green", 4, {0, 2.88f, 0}, {205.8, 255.0, 157.4}},
    {"green", 5, {0, 5.76f, 0}, {231.5, 255.0, 202.1}},
    {"green", 6, {0, 11.52f, 0}, {245.1, 255.0, 228.2}},
    {"blue", -5, {0, 0, 0.005625f}, {0.0, 0.0, 5.9}},
    {"blue", -3, {0, 0, 0.0225f}, {0.0, 0.0, 37.1}},
    {"blue", -1, {0, 0, 0.09f}, {0.0, 0.0, 109.5}},
    {"blue", 0, {0, 0, 0.18f}, {0.0, 0.0, 163.3}},
    {"blue", 1, {0, 0, 0.36f}, {0.0, 0.0, 207.9}},
    {"blue", 2, {0, 0, 0.72f}, {42.3, 67.8, 234.4}},
    {"blue", 3, {0, 0, 1.44f}, {102.9, 140.8, 248.4}},
    {"blue", 4, {0, 0, 2.88f}, {151.8, 194.4, 254.9}},
    {"blue", 5, {0, 0, 5.76f}, {177.7, 226.2, 255.0}},
    {"blue", 6, {0, 0, 11.52f}, {208.5, 242.4, 255.0}},
    {"cyan", -5, {0, 0.005625f, 0.005625f}, {0.0, 6.6, 6.8}},
    {"cyan", -3, {0, 0.0225f, 0.0225f}, {0.0, 39.4, 39.9}},
    {"cyan", -1, {0, 0.09f, 0.09f}, {0.0, 115.8, 116.2}},
    {"cyan", 0, {0, 0.18f, 0.18f}, {0.0, 169.7, 169.2}},
    {"cyan", 1, {0, 0.36f, 0.36f}, {59.8, 211.1, 209.2}},
    {"cyan", 2, {0, 0.72f, 0.72f}, {135.3, 234.7, 232.6}},
    {"cyan", 3, {0, 1.44f, 1.44f}, {192.5, 246.8, 245.3}},
    {"cyan", 4, {0, 2.88f, 2.88f}, {223.6, 253.0, 252.0}},
    {"cyan", 5, {0, 5.76f, 5.76f}, {240.8, 255.0, 255.0}},
    {"cyan", 6, {0, 11.52f, 11.52f}, {249.8, 255.0, 255.0}},
    {"magenta", -5, {0.005625f, 0, 0.005625f}, {5.4, 0.0, 6.3}},
    {"magenta", -3, {0.0225f, 0, 0.0225f}, {35.0, 0.0, 38.1}},
    {"magenta", -1, {0.09f, 0, 0.09f}, {107.2, 0.0, 111.5}},
    {"magenta", 0, {0.18f, 0, 0.18f}, {166.8, 0.0, 165.7}},
    {"magenta", 1, {0.36f, 0, 0.36f}, {224.0, 0.0, 209.5}},
    {"magenta", 2, {0.72f, 0, 0.72f}, {255.0, 100.0, 235.5}},
    {"magenta", 3, {1.44f, 0, 1.44f}, {255.0, 160.0, 249.3}},
    {"magenta", 4, {2.88f, 0, 2.88f}, {255.0, 202.8, 254.9}},
    {"magenta", 5, {5.76f, 0, 5.76f}, {255.0, 229.0, 255.0}},
    {"magenta", 6, {11.52f, 0, 11.52f}, {255.0, 243.4, 255.0}},
    {"yellow", -5, {0.005625f, 0.005625f, 0}, {6.9, 6.8, 0.0}},
    {"yellow", -3, {0.0225f, 0.0225f, 0}, {40.2, 40.1, 0.0}},
    {"yellow", -1, {0.09f, 0.09f, 0}, {115.7, 115.7, 0.0}},
    {"yellow", 0, {0.18f, 0.18f, 0}, {169.8, 170.7, 0.0}},
    {"yellow", 1, {0.36f, 0.36f, 0}, {211.5, 214.2, 0.0}},
    {"yellow", 2, {0.72f, 0.72f, 0}, {236.1, 240.0, 50.2}},
    {"yellow", 3, {1.44f, 1.44f, 0}, {249.0, 253.0, 119.8}},
    {"yellow", 4, {2.88f, 2.88f, 0}, {254.9, 255.0, 177.8}},
    {"yellow", 5, {5.76f, 5.76f, 0}, {255.0, 255.0, 214.1}},
    {"yellow", 6, {11.52f, 11.52f, 0}, {255.0, 255.0, 235.1}},
    {"torch", -5, {0.005625f, 0.00129769f, 0}, {7.3, 0.5, 0.0}},
    {"torch", -3, {0.0225f, 0.00519075f, 0}, {36.3, 5.7, 0.0}},
    {"torch", -1, {0.09f, 0.020763f, 0}, {105.1, 37.4, 0.0}},
    {"torch", 0, {0.18f, 0.041526f, 0}, {160.7, 69.0, 0.0}},
    {"torch", 1, {0.36f, 0.083052f, 0}, {217.1, 117.6, 0.0}},
    {"torch", 2, {0.72f, 0.166104f, 0}, {249.1, 172.1, 0.0}},
    {"torch", 3, {1.44f, 0.332208f, 0}, {255.0, 213.1, 0.0}},
    {"torch", 4, {2.88f, 0.664416f, 0}, {255.0, 239.1, 68.5}},
    {"torch", 5, {5.76f, 1.32883f, 0}, {255.0, 251.9, 135.5}},
    {"torch", 6, {11.52f, 2.65766f, 0}, {255.0, 255.0, 188.6}},
    {"ember", -5, {0.005625f, 0.00163125f, 0.0001125f}, {7.1, 0.7, 0.0}},
    {"ember", -3, {0.0225f, 0.006525f, 0.00045f}, {36.6, 8.8, 0.1}},
    {"ember", -1, {0.09f, 0.0261f, 0.0018f}, {107.0, 46.4, 1.5}},
    {"ember", 0, {0.18f, 0.0522f, 0.0036f}, {163.0, 82.0, 6.3}},
    {"ember", 1, {0.36f, 0.1044f, 0.0072f}, {217.0, 133.4, 21.5}},
    {"ember", 2, {0.72f, 0.2088f, 0.0144f}, {246.6, 186.0, 41.7}},
    {"ember", 3, {1.44f, 0.4176f, 0.0288f}, {255.0, 221.6, 77.6}},
    {"ember", 4, {2.88f, 0.8352f, 0.0576f}, {255.0, 241.8, 139.2}},
    {"ember", 5, {5.76f, 1.6704f, 0.1152f}, {255.0, 251.4, 190.3}},
    {"ember", 6, {11.52f, 3.3408f, 0.2304f}, {255.0, 255.0, 221.3}},
    {"sky low", -5, {0.00192375f, 0.00349312f, 0.005625f}, {1.1, 3.1, 6.5}},
    {"sky low", -3, {0.007695f, 0.0139725f, 0.0225f}, {11.5, 24.7, 38.9}},
    {"sky low", -1, {0.03078f, 0.05589f, 0.09f}, {53.6, 84.3, 114.7}},
    {"sky low", 0, {0.06156f, 0.11178f, 0.18f}, {94.6, 134.4, 168.0}},
    {"sky low", 1, {0.12312f, 0.22356f, 0.36f}, {147.7, 185.4, 208.5}},
    {"sky low", 2, {0.24624f, 0.44712f, 0.72f}, {191.2, 218.6, 232.7}},
    {"sky low", 3, {0.49248f, 0.89424f, 1.44f}, {220.9, 237.4, 245.4}},
    {"sky low", 4, {0.98496f, 1.78848f, 2.88f}, {239.0, 248.0, 252.2}},
    {"sky low", 5, {1.96992f, 3.57696f, 5.76f}, {248.8, 253.5, 255.0}},
    {"sky low", 6, {3.93984f, 7.15392f, 11.52f}, {253.9, 255.0, 255.0}},
    {"sky high", -5, {0.0013725f, 0.002745f, 0.005625f}, {0.6, 2.0, 6.4}},
    {"sky high", -3, {0.00549f, 0.01098f, 0.0225f}, {6.0, 18.6, 38.7}},
    {"sky high", -1, {0.02196f, 0.04392f, 0.09f}, {37.5, 69.1, 113.1}},
    {"sky high", 0, {0.04392f, 0.08784f, 0.18f}, {73.2, 116.5, 167.3}},
    {"sky high", 1, {0.08784f, 0.17568f, 0.36f}, {122.6, 170.9, 208.4}},
    {"sky high", 2, {0.17568f, 0.35136f, 0.72f}, {171.3, 210.7, 233.2}},
    {"sky high", 3, {0.35136f, 0.70272f, 1.44f}, {206.7, 233.4, 246.1}},
    {"sky high", 4, {0.70272f, 1.40544f, 2.88f}, {231.0, 245.7, 252.5}},
    {"sky high", 5, {1.40544f, 2.81088f, 5.76f}, {244.6, 252.4, 255.0}},
    {"sky high", 6, {2.81088f, 5.62176f, 11.52f}, {251.7, 255.0, 255.0}},
    {"grass", -5, {0.00275625f, 0.005625f, 0.0018f}, {2.1, 6.8, 1.2}},
    {"grass", -3, {0.011025f, 0.0225f, 0.0072f}, {19.5, 39.9, 12.7}},
    {"grass", -1, {0.0441f, 0.09f, 0.0288f}, {72.0, 116.1, 55.0}},
    {"grass", 0, {0.0882f, 0.18f, 0.0576f}, {119.5, 170.3, 95.9}},
    {"grass", 1, {0.1764f, 0.36f, 0.1152f}, {171.5, 211.4, 148.3}},
    {"grass", 2, {0.3528f, 0.72f, 0.2304f}, {208.0, 234.2, 194.4}},
    {"grass", 3, {0.7056f, 1.44f, 0.4608f}, {231.6, 246.4, 223.4}},
    {"grass", 4, {1.4112f, 2.88f, 0.9216f}, {244.7, 252.7, 240.2}},
    {"grass", 5, {2.8224f, 5.76f, 1.8432f}, {251.8, 255.0, 249.3}},
    {"grass", 6, {5.6448f, 11.52f, 3.6864f}, {255.0, 255.0, 254.2}},
    {"skin light", -5, {0.005625f, 0.00320625f, 0.00230625f}, {7.2, 2.6, 1.7}},
    {"skin light", -3, {0.0225f, 0.012825f, 0.009225f}, {38.1, 23.2, 16.5}},
    {"skin light", -1, {0.09f, 0.0513f, 0.0369f}, {111.8, 80.4, 64.4}},
    {"skin light", 0, {0.18f, 0.1026f, 0.0738f}, {166.1, 129.4, 107.5}},
    {"skin light", 1, {0.36f, 0.2052f, 0.1476f}, {209.1, 180.4, 160.2}},
    {"skin light", 2, {0.72f, 0.4104f, 0.2952f}, {233.1, 214.8, 202.7}},
    {"skin light", 3, {1.44f, 0.8208f, 0.5904f}, {245.7, 235.1, 228.2}},
    {"skin light", 4, {2.88f, 1.6416f, 1.1808f}, {252.4, 246.6, 242.8}},
    {"skin light", 5, {5.76f, 3.2832f, 2.3616f}, {255.0, 252.8, 250.7}},
    {"skin light", 6, {11.52f, 6.5664f, 4.7232f}, {255.0, 255.0, 254.9}},
    {"skin dark", -5, {0.005625f, 0.00275625f, 0.0019125f}, {7.3, 2.0, 1.3}},
    {"skin dark", -3, {0.0225f, 0.011025f, 0.00765f}, {37.8, 19.6, 13.0}},
    {"skin dark", -1, {0.09f, 0.0441f, 0.0306f}, {110.4, 72.4, 55.8}},
    {"skin dark", 0, {0.18f, 0.0882f, 0.0612f}, {165.1, 118.4, 95.2}},
    {"skin dark", 1, {0.36f, 0.1764f, 0.1224f}, {210.0, 171.0, 147.0}},
    {"skin dark", 2, {0.72f, 0.3528f, 0.2448f}, {234.6, 208.8, 193.8}},
    {"skin dark", 3, {1.44f, 0.7056f, 0.4896f}, {246.9, 231.8, 223.1}},
    {"skin dark", 4, {2.88f, 1.4112f, 0.9792f}, {253.1, 244.7, 239.9}},
    {"skin dark", 5, {5.76f, 2.8224f, 1.9584f}, {255.0, 251.8, 249.2}},
    {"skin dark", 6, {11.52f, 5.6448f, 3.9168f}, {255.0, 255.0, 254.1}},
    {"roof", -5, {0.005625f, 0.00253125f, 0.00118125f}, {7.1, 1.8, 0.7}},
    {"roof", -3, {0.0225f, 0.010125f, 0.004725f}, {37.7, 17.7, 6.7}},
    {"roof", -1, {0.09f, 0.0405f, 0.0189f}, {110.4, 67.4, 38.4}},
    {"roof", 0, {0.18f, 0.081f, 0.0378f}, {165.8, 112.0, 69.7}},
    {"roof", 1, {0.36f, 0.162f, 0.0756f}, {212.9, 165.2, 115.0}},
    {"roof", 2, {0.72f, 0.324f, 0.1512f}, {237.9, 205.9, 167.3}},
    {"roof", 3, {1.44f, 0.648f, 0.3024f}, {249.4, 230.1, 206.7}},
    {"roof", 4, {2.88f, 1.296f, 0.6048f}, {254.6, 244.0, 230.6}},
    {"roof", 5, {5.76f, 2.592f, 1.2096f}, {255.0, 251.4, 244.1}},
    {"roof", 6, {11.52f, 5.184f, 2.4192f}, {255.0, 255.0, 251.5}},
    {"violet", -5, {0.00253125f, 0.0012375f, 0.005625f}, {1.7, 0.3, 6.3}},
    {"violet", -3, {0.010125f, 0.00495f, 0.0225f}, {16.5, 3.6, 38.3}},
    {"violet", -1, {0.0405f, 0.0198f, 0.09f}, {64.3, 30.4, 112.3}},
    {"violet", 0, {0.081f, 0.0396f, 0.18f}, {109.1, 65.1, 166.0}},
    {"violet", 1, {0.162f, 0.0792f, 0.36f}, {164.3, 119.8, 208.7}},
    {"violet", 2, {0.324f, 0.1584f, 0.72f}, {207.3, 175.9, 233.6}},
    {"violet", 3, {0.648f, 0.3168f, 1.44f}, {231.8, 212.5, 247.1}},
    {"violet", 4, {1.296f, 0.6336f, 2.88f}, {245.1, 234.1, 253.2}},
    {"violet", 5, {2.592f, 1.2672f, 5.76f}, {252.0, 246.1, 255.0}},
    {"violet", 6, {5.184f, 2.5344f, 11.52f}, {255.0, 252.5, 255.0}},
};

// Exposed so that a stored value of 1 is 1.
const float kEv100 = std::log2(1 / 1.2f);
std::array<int, 3> shown(std::array<float, 3> light, render::ToneCurve curve = render::ToneCurve::filmic) {
    const render::Image image{.buffer = Buffer::hdr, .width = 1, .height = 1, .channels = 3, .values = {light[0], light[1], light[2]}};
    const auto rgba = render::to_display(image, kEv100, curve);
    return {rgba[0], rgba[1], rgba[2]};
}

}  // namespace

TEST_CASE("light comes to the screen as Unreal shows it by default") {
    double greys = 0, colours = 0, sum = 0;
    for (const Point& p : kPoints) {
        const auto is = shown(p.light);
        CAPTURE(p.color);
        CAPTURE(p.stops);
        for (std::size_t c = 0; c < 3; ++c) {
            const double off = std::fabs(static_cast<double>(is[c]) - p.shown[c]);
            const std::string_view name = p.color;
            const bool grey = name == "grey", strong = name == "green" || name == "cyan" || name == "magenta";  // at the edge of what a screen shows
            CHECK(off <= (grey ? 2.5 : strong ? 15 : 6.5));
            (grey ? greys : colours) = std::max(grey ? greys : colours, off);
            sum += off / (3.0 * static_cast<double>(std::size(kPoints)));
        }
    }
    MESSAGE("difference from Unreal's cards, of 255: ", sum, " on average, greys at most ", greys, ", colours at most ", colours);
    CHECK(sum <= 1);
}

TEST_CASE("a grey card, bright colours and extreme light look as they should") {
    CHECK(std::abs(shown({0.18f, 0.18f, 0.18f})[0] - 168) <= 1);  // what the default look promises
    CHECK(std::abs(shown({0.18f, 0.18f, 0.18f}, render::ToneCurve::linear)[0] - 118) <= 1);
    CHECK(shown({0, 0, 0}) == std::array{0, 0, 0});
    // Blue light never turns violet: red stays below green once either is seen.
    for (float light = 0.1f; light < 1000; light *= 1.2f) {
        const auto is = shown({0, 0, light});
        CAPTURE(light);
        CHECK(is[0] <= is[1]);
    }
    // More light never makes any channel darker, except that a channel at 0 may wait there.
    for (const auto& c : {std::array{1.0f, 1.0f, 1.0f}, std::array{1.0f, 0.0f, 0.0f}, std::array{0.0f, 1.0f, 0.0f}, std::array{0.0f, 0.0f, 1.0f}, std::array{1.0f, 0.55f, 0.2f}, std::array{0.12f, 0.3f, 0.9f}}) {
        std::array<int, 3> before{};
        for (float light = 1e-3f; light < 1e5f; light *= 1.1f) {
            const auto is = shown({c[0] * light, c[1] * light, c[2] * light});
            CAPTURE(light);
            for (std::size_t i = 0; i < 3; ++i) CHECK((is[i] >= before[i] - 1 || is[i] <= 30));
            before = is;
        }
        CHECK(std::ranges::min(before) >= 250);  // white in the end
    }
    for (const float huge : {1e6f, 1e20f, std::numeric_limits<float>::max(), std::numeric_limits<float>::infinity()}) CHECK(shown({huge, huge, huge}) == std::array{255, 255, 255});
    CHECK(std::ranges::min(shown({0, 0, std::numeric_limits<float>::infinity()})) >= 250);
}

TEST_CASE("automatic exposure reads a picture as Unreal does") {
    // Glowing panels and the light that Unreal 5.8.4 took each for, in nits, by default on 2026-12-24: 0.36, which is middle grey and one
    // stop of compensation, over the factor it had chosen. docs/research/default-look.md says how it was measured.
    struct Patch { float left, right, top, bottom; std::array<float, 3> light; };
    struct Panel { const char* name; std::array<float, 3> rest; std::vector<Patch> patches; double taken; };
    const auto grey = [](float v) { return std::array{v, v, v}; };
    const auto dark = [&](float ev100) { return std::vector<Patch>{{0, 0.4f, 0, 1, grey(0.125f * std::exp2(ev100))}}; };
    std::vector<Patch> steps;
    for (int k = 0; k < 16; ++k) steps.push_back({static_cast<float>(k) / 16, static_cast<float>(k + 1) / 16, 0, 1, grey(100 * std::exp2(static_cast<float>(k - 8)))});
    const Panel panels[] = {
        {"even", grey(100), {}, 101.3},
        {"halves", grey(12.5f), {{0.5f, 1, 0, 1, grey(800)}}, 99.43},
        {"8 % bright", grey(100), {{0, 0.08f, 0, 1, grey(25600)}}, 101.3},
        {"8 % dark", grey(100), {{0, 0.08f, 0, 1, grey(100.0f / 256)}}, 100.4},
        {"bright middle", grey(100), {{0.25f, 0.75f, 0.25f, 0.75f, grey(1600)}}, 167.5},
        {"bright corners", grey(100), {{0, 0.25f, 0, 0.25f, grey(1600)}, {0.75f, 1, 0, 0.25f, grey(1600)}, {0, 0.25f, 0.75f, 1, grey(1600)}, {0.75f, 1, 0.75f, 1, grey(1600)}}, 167.0},
        {"steps", grey(100), steps, 70.16},
        {"40 % black", grey(100), {{0, 0.4f, 0, 1, grey(0)}}, 101.3},
        {"40 % at EV100 -10", grey(100), dark(-10), 101.3}, {"-7", grey(100), dark(-7), 101.3}, {"-4", grey(100), dark(-4), 2.933},
        {"-2", grey(100), dark(-2), 4.955}, {"0", grey(100), dark(0), 8.393}, {"3", grey(100), dark(3), 17.72},
        {"a room, -10", grey(1), dark(-10), 0.997}, {"a room, -7", grey(1), dark(-7), 0.997}, {"a room, -5", grey(1), dark(-5), 0.1262}, {"a room, -3", grey(1), dark(-3), 0.2133},
        {"red", {470.37f, 0, 0}, {}, 154.0}, {"green", {0, 139.82f, 0}, {}, 46.99}, {"blue", {0, 0, 1385.04f}, {}, 464.2},
    };
    for (const Panel& panel : panels) {
        std::vector<float> cells;
        for (int y = 0; y < 90; ++y)
            for (int x = 0; x < 160; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / 160, v = (static_cast<float>(y) + 0.5f) / 90;
                auto light = panel.rest;
                for (const Patch& p : panel.patches)
                    if (u > p.left && u < p.right && v > p.top && v < p.bottom) light = p.light;
                cells.push_back(std::log2(std::max((light[0] + light[1] + light[2]) / 3, 1e-30f)));
                cells.push_back(0);
            }
        const auto ev100 = render::metering::ev100_of(cells, 0);
        CAPTURE(panel.name);
        REQUIRE(ev100.has_value());
        CHECK(std::fabs(static_cast<double>(*ev100) + std::log2(0.18 * 1.2) - std::log2(panel.taken)) <= 0.05);
    }
    // Of too little light to count, it is as dark as it gets, with no jump on the way there; black is no light to go by.
    CHECK(std::fabs(render::metering::ev100_of(std::vector<float>{-30, 0, -12, 1}, 0).value_or(0) - render::metering::kDarkest) < 1e-3f);
    CHECK_FALSE(render::metering::ev100_of(std::vector<float>{std::log2(1e-30f), 0, std::log2(1e-30f), 0}, 0).has_value());
}

TEST_CASE("without any settings a grey card looks the same by day and in a room, and darker at night") {
    // Level ground of albedo 0.18 under the sun at 45 degrees and its sky, with a camera as it comes.
    const auto card = [](float lux, float local = render::Settings{}.local_exposure) {
        Stage s;
        s.add({{"DirectionalLight", lux < 0 ? std::string("{}") : std::format(R"({{"lux":{}}})", lux)}, {"Transform", R"({"rotation":{"deg":[-45,30,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", R"({"base_color":[0.18,0.18,0.18],"roughness":1})"}});
        s.add({{"Camera", "{}"}, {"Transform", R"({"position":[0,1.7,0],"rotation":{"deg":[-8,0,0]}})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        CHECK_FALSE(scene->default_camera()->ev100);
        const auto r = draw(scene, *scene->default_camera(), {Buffer::final}, [&](auto& q) { q.width = 320; q.height = 180; q.frames = 8; q.ev100 = q.camera.ev100; q.settings.local_exposure = local; });
        const auto& b = r.images[0].bytes;
        double sum = 0;  // near the lower edge
        for (std::size_t y = 150; y < 170; ++y)
            for (std::size_t x = 100; x < 220; ++x)
                for (std::size_t c = 0; c < 3; ++c) sum += b[(y * 320 + x) * 4 + c] / (20.0 * 120 * 3);
        MESSAGE(lux, " lux: EV100 ", r.ev100, ", the card is ", sum, " of 255");
        return sum;
    };
    const double usual = card(-1), day = card(100000), room = card(150), street = card(10), moon = card(0.25f), stars = card(0.001f);
    CHECK(usual == day);  // the sun as it comes
    CHECK(std::fabs(day - 165) <= 12);  // 0.06 stops below middle grey, which is 168
    CHECK(room <= day + 1);
    CHECK(room > day - 8);  // 100 lux on the card: a tenth of a stop darker
    CHECK(street < day - 12);
    CHECK(street > 80);
    CHECK(moon < street - 20);
    CHECK(moon > 20);
    CHECK(stars < 5);
    CHECK(std::fabs(card(0.25f, 0) - moon) <= 2);  // local exposure knows that night is meant to be dark
}

TEST_CASE("night looks darker than day only under a sky, or as far as the camera says") {
    // Ground under a lamp that gives it 10 lux. The sun is too weak to see, but it makes a sky, unless that is turned off.
    const auto seen = [](bool sky, std::string_view camera) {
        Stage s;
        s.add({{"DirectionalLight", R"({"lux":0.0001})"}, {"Transform", R"({"rotation":{"deg":[-45,30,0]}})"}, {"SkyLight", sky ? "{}" : R"({"intensity":0})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", R"({"base_color":[0.18,0.18,0.18],"roughness":1})"}});
        s.add({{"PointLight", R"({"lumens":4524})"}, {"Transform", R"({"position":[0,6,0]})"}});
        s.add({{"Camera", camera}, {"Transform", R"({"position":[0,3,0],"rotation":{"deg":[-90,0,0]}})"}});
        const auto scene = s.extract();
        CHECK(scene->issues.empty());
        return draw(scene, *scene->default_camera(), {Buffer::final}, [](auto& q) { q.width = 160; q.height = 90; q.frames = 4; q.ev100 = {}; });
    };
    const std::string_view automatic = "{}", none = R"({"night_darkness":0})", half = R"({"night_darkness":0.5})", all = R"({"night_darkness":1})";
    const auto cellar = seen(false, automatic), street = seen(true, automatic);
    const float taken = street.ev100 - cellar.ev100;
    MESSAGE("10 lux: EV100 ", cellar.ev100, " without a sky, ", street.ev100, " under one");
    CHECK(taken > 0.9f);
    CHECK(taken < 1.4f);
    CHECK(cellar.images[0].bytes == seen(false, none).images[0].bytes);
    CHECK(street.images[0].bytes == seen(true, all).images[0].bytes);
    CHECK(std::fabs(seen(true, none).ev100 - cellar.ev100) < 0.02f);
    CHECK(std::fabs(seen(false, all).ev100 - street.ev100) < 0.02f);
    CHECK(std::fabs(seen(false, half).ev100 - cellar.ev100 - taken / 2) < 0.02f);
}

TEST_CASE("an even picture is middle grey whatever its colour, and a lamp in the dark looks like a lamp") {
    // Ground of one colour in even light, and lamps in a black room: in fast mode they light nothing. Without a vignette, as Unreal's panels were read.
    const auto seen = [](const std::function<void(Stage&)>& build, std::array<std::size_t, 2> at) {
        Stage s;
        build(s);
        const auto r = draw(s.extract(), look({0, 2, 4}, {0, 0, 0}), {Buffer::final}, [&](auto& q) { q.width = 320; q.height = 180; q.frames = 8; q.ev100 = {}; q.settings.vignette = 0; });
        std::array<int, 3> out{};
        for (std::size_t c = 0; c < 3; ++c) out[c] = r.images[0].bytes[(at[1] * 320 + at[0]) * 4 + c];
        MESSAGE("EV100 ", r.ev100, " shows ", out[0], " ", out[1], " ", out[2]);
        return out;
    };
    const auto ground = [&](double albedo) {
        return seen([&](Stage& s) {
            s.add({{"SkyLight", R"({"nits":100})"}});
            s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[1000,1,1000]})"}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"roughness":1}})", albedo)}});
        }, {160, 90})[1];
    };
    const int white = ground(0.8), grey = ground(0.18), black = ground(0.04);
    // The picture alone decides, as in Unreal: nothing in it says whether the ground is white in little light or black in much.
    CHECK(std::abs(grey - 169) <= 4);
    CHECK(std::abs(white - grey) <= 4);
    CHECK(std::abs(black - grey) <= 4);
    const auto lamp = [&](const char* color) {
        return seen([&](Stage& s) {
            s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"scale":[2,2,2]})"}, {"Material", std::format(R"({{"base_color":[0.1,0.1,0.1],"emissive_color":{},"emissive_nits":3000}})", color)}});
        }, {160, 90});
    };
    CHECK(std::ranges::min(lamp("[1,1,1]")) > 225);
    const auto blue = lamp("[0.05,0.5,1]");
    CHECK(blue[2] > 235);
    CHECK(blue[0] < blue[2] - 40);  // and still blue
}

TEST_CASE("automatic exposure of an even picture shows it as middle grey, and has no step where night begins") {
    // Ground straight below the camera under a uniform sky, which is no night by itself.
    const auto ev = [](double albedo, double nits) {
        render::RenderCamera camera = look({0, 2, 0.01f}, {0, 0, 0});
        camera.night_darkness = 1;
        Stage s;
        s.add({{"SkyLight", std::format(R"({{"nits":{}}})", nits)}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[100,1,100]})"}, {"Material", std::format(R"({{"base_color":[{0},{0},{0}],"roughness":1}})", albedo)}});
        return static_cast<double>(draw(s.extract(), camera, {Buffer::final}, [](auto& q) { q.width = 128; q.height = 72; q.ev100 = {}; }).ev100);
    };
    const double grey = ev(0.18, 1000);
    for (const double albedo : {0.04, 0.1, 0.4, 0.8, 0.9}) {
        const double stops = std::log2(albedo / 0.18), off = ev(albedo, 1000) - grey - stops;
        MESSAGE("albedo ", albedo, " moves the exposure by ", stops + off, " stops, its light by ", stops);
        CHECK(std::fabs(off) <= (albedo < 0.1 ? 0.35 : 0.15));  // the gloss adds light, to ground of 0.04 a quarter of what it sends otherwise
    }
    double last = ev(0.18, 80);
    for (double nits = 80 / std::exp2(0.125); nits > 10; nits /= std::exp2(0.125)) {
        const double now = ev(0.18, nits);
        CAPTURE(nits);
        CHECK((last - now) / 0.125 > 0.65);
        CHECK((last - now) / 0.125 < 1.05);
        last = now;
    }
}

TEST_CASE("a camera keeps its own exposure only if it is told to") {
    Stage s;
    const EntityId id = s.add({{"Camera", R"({"exposure_ev100":9})"}});
    const auto ignored = s.extract();
    CHECK_FALSE(ignored->default_camera()->ev100);
    REQUIRE(ignored->issues.size() == 1);
    CHECK(ignored->issues[0].message.contains("manual_exposure"));
    s.patch(id, "Camera", R"({"manual_exposure":true})");
    const auto kept = s.extract();
    CHECK(kept->issues.empty());
    CHECK(kept->default_camera()->ev100 == 9.0f);
}

TEST_CASE("the shader shows what the CPU copy of the curve computes") {
    // Glowing boxes in the dark, each with a colour of its own.
    constexpr int kColumns = 24, kRows = 12;
    constexpr std::array<std::array<float, 3>, kRows> kColors{{{1, 1, 1}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {0, 1, 1}, {1, 0, 1}, {1, 0.25f, 0.02f}, {0.17f, 0.08f, 0.05f}, {0.54f, 0.3f, 0.22f}, {0.12f, 0.2f, 0.33f}, {0.12f, 0.3f, 0.9f}}};
    Stage s;
    for (int y = 0; y < kRows; ++y)
        for (int x = 0; x < kColumns; ++x) {
            const auto& c = kColors[static_cast<std::size_t>(y)];
            s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},0],"scale":[1,1,0.1]}})", x + 0.5 - kColumns / 2, y + 0.5 - kRows / 2)},
                   {"Material", std::format(R"({{"base_color":[0,0,0],"emissive_color":[{},{},{}],"emissive_nits":{}}})", c[0], c[1], c[2], 1000 * std::exp2(x * 0.6 - 8))}});
        }
    render::RenderCamera camera = look({0, 0, 5}, {0, 0, 0});
    camera.orthographic = true;
    camera.ortho_height = kRows;
    const auto scene = s.extract();
    for (const auto curve : {render::ToneCurve::filmic, render::ToneCurve::linear}) {
        const auto r = draw(scene, camera, {Buffer::final, Buffer::hdr}, [&](auto& q) { q.width = kColumns * 16; q.height = kRows * 16; q.ev100 = 10.0f; q.settings.tone_curve = curve; q.settings.bloom = q.settings.local_exposure = q.settings.vignette = 0; });
        const auto expected = render::to_display(r.images[1], r.ev100, curve);
        double sum = 0;
        int most = 0;
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const int d = int{r.images[0].bytes[i]} - int{expected[i]};
            most = std::max(most, std::abs(d));
            sum += d;
        }
        CAPTURE(render::to_string(curve));
#ifdef _WIN32
        CHECK(most <= 2);  // the dither, and what D3D12 allows a system to be off when it rounds to 8 bits: 0.1 of a step
#else
        CHECK(most <= 1);  // the shader's dither
#endif
        CHECK(std::fabs(sum / static_cast<double>(expected.size())) < 0.05);
        CHECK(std::ranges::max(expected) == 255);
    }
}

TEST_CASE("extreme light and exposure leave no broken pixels") {
    Stage s;
    s.add({{"DirectionalLight", R"({"lux":10000000})"}, {"Transform", R"({"rotation":{"deg":[-60,20,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:plane"})"}, {"Transform", R"({"scale":[40,1,40]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[0,1,0]})"}, {"Material", R"({"emissive_nits":1000000000,"emissive_color":[1,0.2,0]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}, {"Transform", R"({"position":[1.5,1,0]})"}, {"Material", R"({"metallic":1,"roughness":0})"}});
    const auto scene = s.extract();
    for (const std::optional<float> ev100 : {std::optional<float>(-20.0f), std::optional<float>(30.0f), std::optional<float>()}) {
        const auto r = draw(scene, look({0, 2, 5}, {0, 1, 0}), {Buffer::final, Buffer::hdr}, [&](auto& q) { q.ev100 = ev100; q.frames = 4; });
        const auto numbers = render::statistics(r.images[1]);
        CAPTURE(r.ev100);
        CHECK(numbers.nan_count + numbers.infinite_count == 0);
        const auto& b = r.images[0].bytes;  // the glowing sphere in the middle
        const std::size_t at = (std::size_t{128} * 256 + 128) * 4;
        if (!ev100 || *ev100 < 0) CHECK(b[at] >= 250);
        if (ev100 == -20.0f) CHECK(std::ranges::min(b) >= 250);
    }
}
