#include <catch2/catch_all.hpp>

#include "core/json/Json.h"

#include <limits>

using namespace ousia::core;

TEST_CASE("Json parses every value type", "[core][json]")
{
    const auto json = Json::parse(R"({"a":1,"b":-2.5,"c":"x\"y","d":true,"e":null,"f":[1,"two",false],"g":{"h":[]}})");
    REQUIRE(json.has_value());
    REQUIRE(json->isObject());
    CHECK(json->size() == 7);
    CHECK((*json)["a"].type() == Json::Type::Integer);
    CHECK((*json)["a"].toInt() == 1);
    CHECK((*json)["b"].toDouble() == -2.5);
    CHECK((*json)["b"].isReal());
    CHECK((*json)["c"].toString() == "x\"y");
    CHECK((*json)["d"].toBool());
    CHECK((*json)["e"].isNull());
    CHECK((*json)["f"].isArray());
    CHECK((*json)["f"].size() == 3);
    CHECK((*json)["f"][1].toString() == "two");
    CHECK((*json)["f"][2].toBool() == false);
    CHECK((*json)["g"]["h"].isArray());
}

TEST_CASE("Json dump is canonical and round-trips", "[core][json]")
{
    Json json = Json::object();
    json["zeta"] = 1;
    json["alpha"]["nested"] = "v";
    json["list"] = Json::fromStrings({"a", "b"});
    json["real"] = 2.0;
    json["big"] = std::int64_t{9007199254740993LL};
    json["flag"] = false;
    json["nothing"] = nullptr;

    const std::string text = json.dump();
    // Sorted keys, integers without a fraction, reals kept distinguishable.
    CHECK(text == R"({"alpha":{"nested":"v"},"big":9007199254740993,"flag":false,"list":["a","b"],"nothing":null,"real":2.0,"zeta":1})");

    const auto back = Json::parse(text);
    REQUIRE(back.has_value());
    CHECK(*back == json);
}

TEST_CASE("Json handles escapes and non-ASCII text", "[core][json]")
{
    const auto json = Json::parse(R"({"s":"\u4e2d\u6587 \uD83D\uDE00 \n\t\"\\ \/","k":"A\u0001"})");
    REQUIRE(json.has_value());
    CHECK((*json)["s"].toString() == "\xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80 \n\t\"\\ /");
    CHECK((*json)["k"].toString() == "A\x01");

    Json round;
    round["s"] = (*json)["s"].toString();
    const auto again = Json::parse(round.dump());
    REQUIRE(again.has_value());
    CHECK((*again)["s"].toString() == (*json)["s"].toString());
}

TEST_CASE("Json rejects malformed documents with an error position", "[core][json]")
{
    for (const char* bad : {"", "{", "[1,]", "{\"a\":}", "tru", "\"unterminated", "01", "1.", "nul", "{\"a\" 1}", "[1] x"}) {
        std::string error;
        CHECK_FALSE(Json::parse(bad, &error).has_value());
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Json non-finite reals serialise as null", "[core][json]")
{
    Json json = Json::array();
    json.push_back(std::numeric_limits<double>::quiet_NaN());
    json.push_back(std::numeric_limits<double>::infinity());
    CHECK(json.dump() == "[null,null]");
}

TEST_CASE("Json accessors are lenient", "[core][json]")
{
    const Json json = Json::object();
    CHECK(json["missing"].isNull());
    CHECK(json["missing"]["deeper"].toInt(7) == 7);
    CHECK(Json("text").toInt(3) == 3);
    CHECK(Json(2).toString() == "2");
    CHECK(Json(false).toBool(true) == false);
    CHECK(Json(1.9).toInt() == 1);
    CHECK(Json::toStrings(Json::parse(R"(["a",1])").value()) == std::vector<std::string>{"a", "1"});
}

TEST_CASE("Json mutable access builds containers", "[core][json]")
{
    Json json;
    json["a"][2] = "x";
    CHECK(json.dump() == R"({"a":[null,null,"x"]})");
    json["a"].push_back(5);
    CHECK(json["a"].size() == 4);
    json.erase("a");
    CHECK(json.dump() == "{}");
}

TEST_CASE("Json numbers round-trip through their exact double values", "[core][json]")
{
    const double values[] = {0.1, 1e300, -5e-9, 123456789.123456789, 3.141592653589793};
    for (const double value : values) {
        auto back = Json::parse(Json(value).dump());
        REQUIRE(back.has_value());
        CHECK(back->toDouble() == value);
    }
}
