#include <catch2/catch_all.hpp>

#include "core/crypto/Sha256.h"
#include "core/util/Clock.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"

using namespace ousia::core;

TEST_CASE("SHA-256 matches published vectors", "[core][sha256]")
{
    CHECK(Sha256::hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256::hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256::hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
        == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    // Streamed updates across block boundaries equal a single shot.
    Sha256 hash;
    const std::string chunk(67, 'a'); // deliberately not a multiple of 64
    for (int i = 0; i < 1000; ++i) {
        hash.update(chunk);
    }
    std::string whole;
    for (int i = 0; i < 1000; ++i) {
        whole += chunk;
    }
    CHECK(hash.hexDigest() == Sha256::hex(whole));
}

TEST_CASE("Column labels convert both ways", "[core][column]")
{
    CHECK(columnLabel(0) == "A");
    CHECK(columnLabel(25) == "Z");
    CHECK(columnLabel(26) == "AA");
    CHECK(columnLabel(27) == "AB");
    CHECK(columnLabel(51) == "AZ");
    CHECK(columnLabel(52) == "BA");
    CHECK(columnLabel(701) == "ZZ");
    CHECK(columnLabel(702) == "AAA");
    CHECK(columnLabel(-1).empty());

    for (int index : {0, 5, 25, 26, 51, 52, 701, 702, 18277}) {
        const auto back = columnIndex(columnLabel(index));
        REQUIRE(back.has_value());
        CHECK(*back == index);
    }
    CHECK_FALSE(columnIndex("").has_value());
    CHECK_FALSE(columnIndex("1").has_value());
    CHECK_FALSE(columnIndex("A1").has_value());
    CHECK(columnIndex("AAAAAAA").has_value()); // 7 letters still fit int32
    CHECK_FALSE(columnIndex("AAAAAAAA").has_value());
    CHECK(columnIndex("ab").value() == 27);
}

TEST_CASE("Text helpers trim, split and compare", "[core][text]")
{
    CHECK(trim("  x\t\n") == "x");
    CHECK(trim("\xEF\xBB\xBF bom ") == "bom");
    CHECK(trim("\xE3\x80\x80\xE5\x85\xA8\xE8\xA7\x92 ") == "\xE5\x85\xA8\xE8\xA7\x92");
    CHECK(trim("") == "");

    const auto parts = split("a,,b,", ',');
    REQUIRE(parts.size() == 4);
    CHECK(parts[0] == "a");
    CHECK(parts[1] == "");
    CHECK(parts[2] == "b");
    CHECK(split("a,,b,", ',', false).size() == 2);
    CHECK(split("", ',', false).empty());

    CHECK(iequalsAscii("Hello", "hELLO"));
    CHECK_FALSE(iequalsAscii("Hello", "hell"));
    CHECK(toUpperAscii("aB9") == "AB9");
    CHECK(replaceAll("a-b-c", "-", "+") == "a+b+c");
    CHECK(replaceAll("abc", "", "x") == "abc");
}

TEST_CASE("Lenient number parsing accepts human input", "[core][text]")
{
    bool percent = true;
    CHECK(parseNumberLenient("1,234.5") == 1234.5);
    CHECK(parseNumberLenient(" $1,234.50 ", &percent) == 1234.5);
    CHECK_FALSE(percent);
    CHECK(parseNumberLenient("-USD 99") == -99.0);
    CHECK(parseNumberLenient("\xC2\xA5" "1 200") == 1200.0);
    CHECK(parseNumberLenient("+7") == 7.0);
    CHECK(parseNumberLenient("12.5%", &percent) == 12.5);
    CHECK(percent);
    CHECK_FALSE(parseNumberLenient("abc").has_value());
    CHECK_FALSE(parseNumberLenient("").has_value());
    CHECK_FALSE(parseNumberLenient("1.2.3").has_value());
    CHECK_FALSE(parseNumber("").has_value());
    CHECK_FALSE(parseNumber("inf").has_value());
    CHECK_FALSE(parseNumber("nan").has_value());
    CHECK_FALSE(parseNumber("0x10").has_value());
    CHECK_FALSE(parseNumber(" 5").has_value()); // no surrounding blanks
    CHECK(parseNumber("1e3") == 1000.0);
    CHECK(parseNumber("-0.5") == -0.5);
}

TEST_CASE("Number formatting helpers", "[core][text]")
{
    CHECK(groupThousands("1234567") == "1,234,567");
    CHECK(groupThousands("-1234") == "-1,234");
    CHECK(groupThousands("999") == "999");
    CHECK(groupThousands("") == "");
    CHECK(shortestNumber(12.5) == "12.5");
    CHECK(shortestNumber(1e21) == "1e+21");
    CHECK(fixedNumber(3.14159, 2) == "3.14");
    CHECK(fixedNumber(2.0, -1) == "2");
    CHECK(utf8Length("\xE4\xB8\xAD\xE6\x96\x87") == 2);
    CHECK(utf8ByteOffset("\xE4\xB8\xAD\xE6\x96\x87", 1) == 3);
}

TEST_CASE("Civil calendar conversions", "[core][clock]")
{
    CHECK(daysFromCivil(1970, 1, 1) == 0);
    CHECK(unixMsFromCivil(CivilTime{1970, 1, 1}, 0) == 0);
    CHECK(daysFromCivil(2000, 3, 1) == 11017);
    CHECK(civilFromUnixMs(0, 0).weekday() == 4); // Thursday

    CivilTime leap{2024, 2, 29, 13, 30, 45, 250};
    const std::int64_t ms = unixMsFromCivil(leap, 0);
    CHECK(civilFromUnixMs(ms, 0) == leap);
    CHECK(leap.weekday() == 4);

    CHECK(isLeapYear(2000));
    CHECK_FALSE(isLeapYear(1900));
    CHECK_FALSE(isLeapYear(2023));
    CHECK(daysInMonth(2024, 2) == 29);
    CHECK(daysInMonth(2023, 2) == 28);

    // An offset of +8h shows the next civil day for late UTC instants.
    CHECK(civilFromUnixMs(0, 480).hour == 8);
    CHECK(unixMsFromCivil(CivilTime{1970, 1, 1, 8}, 480) == 0);
    CHECK(formatIsoTimestamp(ms) == "2024-02-29T13:30:45.250Z");
}
