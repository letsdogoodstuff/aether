#include <cmath>
#include <limits>

#include "aether/core/json.h"
#include "support.h"

using namespace aether;
using test::errors;
using test::ok;

TEST_CASE("errors serialise with the envelope fields, and several at once") {
    const Error one{.code = ErrorCode::invalid_value, .message = "bad", .path = "ops[3].set.Material.roughness",
                    .got = Json(1.5), .hint = "Use 1.0", .retryable = false};
    CHECK(write_json(to_json(Errors{one})) ==
          R"({"code":"invalid_value","message":"bad","path":"ops[3].set.Material.roughness","got":1.5,"hint":"Use 1.0","retryable":false})");
    const Json two = to_json(Errors{one, one});
    REQUIRE(two.find("errors") != nullptr);
    CHECK(two.find("errors")->as_array()->size() == 2);

    Errors many;
    for (int i = 0; i < 1000; ++i) add_error(many, one);
    CHECK(many.size() == kMaxErrors);
    CHECK(many.back().code == ErrorCode::limit_exceeded);
}

TEST_CASE("JSON round trips and keeps number kinds") {
    const std::string text =
        R"({"a":[1,-2,18446744073709551615,0.5,true,null],"b":{"c":"é\n\u0000x"},"":""})";
    const Json value = ok(parse_json(text));
    CHECK(ok(parse_json(write_json(value))) == value);
    CHECK(value.find("a")->as_array()->at(2).as_uint() == std::numeric_limits<std::uint64_t>::max());
    CHECK(value.find("b")->find("c")->as_string()->size() == 5);
    CHECK(write_json(Json(0.1f)) == "0.1");
    CHECK(write_json(Json(std::nan(""))) == "null");

    Json copy = value;
    copy.set("a", 1);
    CHECK(value.find("a")->as_array() != nullptr);  // copies are deep
}

TEST_CASE("malformed JSON is rejected") {
    for (const char* bad : {"", "{", "[1,]", "{\"a\":1}x", "{'a':1}", "NaN", "Infinity", "[1e999]", "// c\n1",
                            "\"\xff\"", "\"\\ud800\"", "01", "{\"a\":1,\"a\":2}"}) {
        CAPTURE(bad);
        CHECK(errors(parse_json(bad)).front().code == ErrorCode::invalid_value);
    }
    std::string wide = "{";
    for (int i = 0; i < 100; ++i) wide += "\"k" + std::to_string(i % 99) + "\":1,";
    wide.back() = '}';
    CHECK_FALSE(parse_json(wide));
}

TEST_CASE("depth and size limits hold without exhausting the stack") {
    const auto nested = [](std::size_t depth) { return std::string(depth, '[') + std::string(depth, ']'); };
    CHECK(parse_json(nested(128)));
    CHECK(errors(parse_json(nested(129))).front().code == ErrorCode::limit_exceeded);
    CHECK_FALSE(parse_json(nested(5'000'000)));
    CHECK_FALSE(parse_json(std::string(5'000'000, '[')));
    CHECK(errors(parse_json("[1,2,3]", {.max_bytes = 3})).front().code == ErrorCode::limit_exceeded);
}

TEST_CASE("random bytes never crash the parser") {
    std::uint64_t state = 12345;
    const std::string alphabet = "{}[]\",:0123456789.eE+-truefalsn \\u\x80\xc3";
    for (int round = 0; round < 20000; ++round) {
        std::string text;
        for (std::size_t i = 0, n = (state >> 40) % 40; i <= n; ++i) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            text += alphabet[(state >> 33) % alphabet.size()];
        }
        if (const auto value = parse_json(text)) CHECK(parse_json(write_json(*value)));
    }
}

TEST_CASE("numbers compare by exact value and NaN equals nothing") {
    const Json nan(std::nan(""));
    CHECK_FALSE(nan == nan);
    CHECK_FALSE(Json(5) == nan);
    CHECK_FALSE(nan == Json(5u));
    CHECK(Json(5) == Json(5u));
    CHECK(Json(5) == Json(5.0f));
    CHECK(Json(0.5) == Json(0.5f));
    CHECK_FALSE(Json(5) == Json(5.5));
    CHECK_FALSE(Json(-1) == Json(std::numeric_limits<std::uint64_t>::max()));
    CHECK_FALSE(Json(std::int64_t{-9007199254740993}) == Json(std::int64_t{-9007199254740992}));
    CHECK_FALSE(Json(std::uint64_t{9007199254740993}) == Json(9007199254740992.0));
    CHECK_FALSE(Json(std::numeric_limits<std::int64_t>::max()) == Json(9223372036854775808.0));
}

TEST_CASE("structured details the engine built replace `got` and are not summarised") {
    using namespace aether;
    Json list = Json::make_array();
    for (int i = 0; i < 100; ++i) list.push(Json(Json::Object{{"nested", Json(Json::Array{i})}}));
    const Errors errors = fail({.code = ErrorCode::conflict, .message = "x", .got = Json("short"), .detail = list}).error();
    CHECK(*to_json(errors).find("got") == list);
}
