
#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "psi/shared/ipc/protocol/Deserializer.h"
#include "psi/shared/ipc/protocol/Serializer.h"

using namespace psi::ipc;
using namespace psi::test;

TEST(SerializeDeserialize_Tests, PodSingle)
{
    uint32_t v = 0xdeadbeef;

    uint8_t data[128] = {};
    auto sz = serializer::serializeType(data, v);
    EXPECT_EQ(sz, sizeof(uint32_t));

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<uint32_t>(data, offset);
    EXPECT_EQ(offset, SIZE_TYPE(4));
    EXPECT_EQ(out, v);
}

TEST(SerializeDeserialize_Tests, PodMultiple)
{
    uint32_t a = 1;
    uint64_t b = 2;
    uint16_t c = 3;

    uint8_t data[128] = {};
    auto sz = serializer::serializeType(data, a, b, c);
    EXPECT_EQ(sz, sizeof(a) + sizeof(b) + sizeof(c));

    SIZE_TYPE offset = 0;

    auto ra = deserializer::deserializeType<uint32_t>(data, offset);
    auto rb = deserializer::deserializeType<uint64_t>(data, offset);
    auto rc = deserializer::deserializeType<uint16_t>(data, offset);

    EXPECT_EQ(ra, a);
    EXPECT_EQ(rb, b);
    EXPECT_EQ(rc, c);
}

TEST(SerializeDeserialize_Tests, StringSingle)
{
    std::string s = "hello ipc";

    uint8_t data[256] = {};
    auto sz = serializer::serializeType(data, s);

    EXPECT_EQ(sz, sizeof(uint64_t) + s.size());

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::string>(data, offset);
    EXPECT_EQ(offset, SIZE_TYPE(STRING_HEADER_SIZE + s.size()));
    EXPECT_EQ(out, s);
}

TEST(SerializeDeserialize_Tests, EmptyString)
{
    std::string s;

    uint8_t data[128] = {};
    auto sz = serializer::serializeType(data, s);

    ASSERT_EQ(sz, sizeof(uint64_t));

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::string>(data, offset);
    EXPECT_EQ(offset, STRING_HEADER_SIZE);
    EXPECT_TRUE(out.empty());
}

TEST(SerializeDeserialize_Tests, TuplePod)
{
    uint32_t a = 10;
    uint64_t b = 20;

    uint8_t data[128] = {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, a, sz);
    serializer::serializeTuple(data, b, sz);

    SIZE_TYPE offset = 0;

    uint32_t ra;
    uint64_t rb;

    deserializer::deserializeTuple(ra, data, offset);
    deserializer::deserializeTuple(rb, data, offset);

    EXPECT_EQ(ra, a);
    EXPECT_EQ(rb, b);
}

TEST(SerializeDeserialize_Tests, TupleWithString)
{
    uint32_t a = 42;
    std::string s = "abc";
    uint64_t b = 999;

    uint8_t data[256] = {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, a, sz);
    serializer::serializeTuple(data, s, sz);
    serializer::serializeTuple(data, b, sz);

    SIZE_TYPE offset = 0;

    uint32_t ra;
    std::string rs;
    uint64_t rb;

    deserializer::deserializeTuple(ra, data, offset);
    deserializer::deserializeTuple(rs, data, offset);
    deserializer::deserializeTuple(rb, data, offset);

    EXPECT_EQ(ra, a);
    EXPECT_EQ(rs, s);
    EXPECT_EQ(rb, b);
}

TEST(SerializeDeserialize_Tests, VariadicWithString)
{
    uint32_t a = 7;
    std::string s = "variadic";
    uint64_t b = 1234;

    uint8_t data[256] = {};
    serializer::serializeType(data, a, s, b);

    auto t = deserializer::deserializeTypeVariadic<uint32_t, std::string, uint64_t>(data,
                                                                                    0,
                                                                                    static_cast<uint32_t *>(nullptr),
                                                                                    static_cast<std::string *>(nullptr),
                                                                                    static_cast<uint64_t *>(nullptr));

    EXPECT_EQ(std::get<0>(t), a);
    EXPECT_EQ(std::get<1>(t), s);
    EXPECT_EQ(std::get<2>(t), b);
}

TEST(SerializeDeserialize_Tests, SizeOfArgsMatchesSerialize)
{
    uint32_t a = 1;
    std::string s = "xyz";
    uint64_t b = 2;

    uint8_t data[256] {};

    auto sz1 = serializer::serializeType(data, a, s, b);
    auto sz2 = serializer::sizeOfArgs(a, s, b);

    EXPECT_EQ(sz1, sz2);
}

TEST(SerializeDeserialize_Tests, VectorPod)
{
    std::vector<uint32_t> v = {1, 2, 3, 4};

    uint8_t data[256] {};
    SIZE_TYPE sz = serializer::serializeType(data, v);
    EXPECT_EQ(sz, SIZE_TYPE(24));

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::vector<uint32_t>>(data, offset);
    EXPECT_EQ(offset, SIZE_TYPE(VECTOR_HEADER_SIZE + v.size() * sizeof(uint32_t)));
    EXPECT_EQ(out.size(), v.size());

    for (size_t i = 0; i < v.size(); ++i) {
        EXPECT_EQ(out[i], v[i]);
    }
}

TEST(SerializeDeserialize_Tests, VectorEmpty)
{
    std::vector<uint32_t> v;

    uint8_t data[64] {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, uint64_t(v.size()), sz);

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::vector<uint32_t>>(data, offset);
    EXPECT_EQ(offset, VECTOR_HEADER_SIZE);
    EXPECT_TRUE(out.empty());
}

TEST(SerializeDeserialize_Tests, VectorString)
{
    std::vector<std::string> v = {"a", "bb", "ccc"};

    uint8_t data[256] {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, uint64_t(v.size()), sz);
    for (auto &e : v) {
        serializer::serializeTuple(data, e, sz);
    }

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::vector<std::string>>(data, offset);
    EXPECT_EQ(out.size(), v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        EXPECT_EQ(out[i], v[i]);
    }
}

TEST(SerializeDeserialize_Tests, TupleWithVector)
{
    uint32_t a = 10;
    std::vector<uint64_t> v = {5, 6, 7};

    uint8_t data[256] {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, a, sz);
    serializer::serializeTuple(data, uint64_t(v.size()), sz);
    for (auto &e : v) {
        serializer::serializeTuple(data, e, sz);
    }

    SIZE_TYPE offset = 0;
    uint32_t ra;
    deserializer::deserializeTuple(ra, data, offset);
    auto rv = deserializer::deserializeType<std::vector<uint64_t>>(data, offset);
    EXPECT_EQ(ra, a);
    EXPECT_EQ(rv.size(), v.size());

    for (size_t i = 0; i < v.size(); ++i) {
        EXPECT_EQ(rv[i], v[i]);
    }
}

TEST(SerializeDeserialize_Tests, VariadicWithVector)
{
    uint32_t a = 3;
    std::vector<uint32_t> v = {8, 9};
    uint64_t b = 99;

    uint8_t data[256] {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, a, sz);
    serializer::serializeTuple(data, uint64_t(v.size()), sz);
    for (auto &e : v) {
        serializer::serializeTuple(data, e, sz);
    }
    serializer::serializeTuple(data, b, sz);
    EXPECT_EQ(sz, size_t(28));

    auto t = deserializer::deserializeTypeVariadic<uint32_t, std::vector<uint32_t>, uint64_t>(
        data,
        0,
        static_cast<uint32_t *>(nullptr),
        static_cast<std::vector<uint32_t> *>(nullptr),
        static_cast<uint64_t *>(nullptr));

    EXPECT_EQ(std::get<0>(t), a);
    EXPECT_EQ(std::get<2>(t), b);

    auto &rv = std::get<1>(t);
    EXPECT_EQ(rv.size(), v.size());
    EXPECT_EQ(rv[0], v[0]);
    EXPECT_EQ(rv[1], v[1]);
}

TEST(SerializeDeserialize_Tests, VectorLarge)
{
    std::vector<uint64_t> v(100);

    for (size_t i = 0; i < v.size(); ++i) {
        v[i] = i * 3;
    }

    uint8_t data[4096] {};
    SIZE_TYPE sz = 0;

    serializer::serializeTuple(data, uint64_t(v.size()), sz);
    for (auto &e : v) {
        serializer::serializeTuple(data, e, sz);
    }

    SIZE_TYPE offset = 0;
    auto out = deserializer::deserializeType<std::vector<uint64_t>>(data, offset);
    EXPECT_EQ(out.size(), v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        EXPECT_EQ(out[i], v[i]);
    }
}

// ---- deserializer::Reader: data of a known size that came from another process ----

TEST(SerializeDeserialize_Tests, reader_takes_what_was_written)
{
    uint8_t data[256] {};
    const std::vector<std::string> strings {"one", "", "three"};
    SIZE_TYPE sz = serializer::serializeType(data, uint32_t(7));
    sz += serializer::serializeType(data + sz, std::string("text"));
    sz += serializer::serializeType(data + sz, strings);
    sz += serializer::serializeType(data + sz, true);

    deserializer::Reader reader(data, sz);
    EXPECT_EQ(deserializer::read<uint32_t>(reader), uint32_t(7));
    EXPECT_TRUE(deserializer::read<std::string>(reader) == "text");
    EXPECT_TRUE(deserializer::read<std::vector<std::string>>(reader) == strings);
    EXPECT_TRUE(deserializer::read<bool>(reader));
    EXPECT_TRUE(reader.finished());
}

TEST(SerializeDeserialize_Tests, reader_stops_at_the_end_of_the_data)
{
    uint8_t data[64] {};
    const SIZE_TYPE sz = serializer::serializeType(data, std::string("0123456789"));

    // one byte short of the string
    deserializer::Reader cut(data, size_t(sz) - 1);
    EXPECT_TRUE(deserializer::read<std::string>(cut).empty());
    EXPECT_FALSE(cut.ok);

    // not even the length fits
    deserializer::Reader noHeader(data, 5);
    EXPECT_TRUE(deserializer::read<std::string>(noHeader).empty());
    EXPECT_FALSE(noHeader.ok);

    // a number at the very end
    deserializer::Reader number(data, 3);
    EXPECT_EQ(deserializer::read<uint32_t>(number), uint32_t(0));
    EXPECT_FALSE(number.ok);

    // after an error nothing is read any more
    EXPECT_EQ(deserializer::read<uint8_t>(number), uint8_t(0));
    EXPECT_FALSE(number.finished());
}

TEST(SerializeDeserialize_Tests, reader_refuses_lengths_that_point_beyond_the_data)
{
    // a string that claims 65535 bytes, a vector that claims 2^40 elements
    uint8_t text[16] {0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 'a', 'b'};
    deserializer::Reader textReader(text, sizeof(text));
    EXPECT_TRUE(deserializer::read<std::string>(textReader).empty());
    EXPECT_FALSE(textReader.ok);

    uint8_t numbers[24] {0, 0, 0, 0, 0, 1, 0, 0};
    deserializer::Reader numbersReader(numbers, sizeof(numbers));
    EXPECT_TRUE(deserializer::read<std::vector<uint64_t>>(numbersReader).empty());
    EXPECT_FALSE(numbersReader.ok);

    // three elements claimed, two present
    uint8_t three[8 + 16] {3};
    deserializer::Reader threeReader(three, sizeof(three));
    EXPECT_TRUE(deserializer::read<std::vector<uint64_t>>(threeReader).empty());
    EXPECT_FALSE(threeReader.ok);

    // strings: 1000 claimed, room for the lengths of two
    uint8_t strings[8 + 16] {0xE8, 0x03};
    deserializer::Reader stringsReader(strings, sizeof(strings));
    EXPECT_TRUE(deserializer::read<std::vector<std::string>>(stringsReader).empty());
    EXPECT_FALSE(stringsReader.ok);
}

TEST(SerializeDeserialize_Tests, reader_takes_long_vectors_of_strings)
{
    // 3000 strings: more than 65535 / sizeof(std::string), which used to be refused
    std::vector<std::string> strings(3000);
    strings[10] = "ten";
    strings[2999] = "last";
    std::vector<uint8_t> data(8 + 3000 * 8 + 16);
    const SIZE_TYPE sz = serializer::serializeType(data.data(), strings);
    EXPECT_EQ(size_t(sz), serializer::serializedSize(strings));

    deserializer::Reader reader(data.data(), sz);
    EXPECT_TRUE(deserializer::read<std::vector<std::string>>(reader) == strings);
    EXPECT_TRUE(reader.finished());
}

TEST(SerializeDeserialize_Tests, reader_reports_what_is_left_over)
{
    uint8_t data[16] {};
    const SIZE_TYPE sz = serializer::serializeType(data, uint32_t(1));
    deserializer::Reader reader(data, size_t(sz) + 2);
    EXPECT_EQ(deserializer::read<uint32_t>(reader), uint32_t(1));
    EXPECT_TRUE(reader.ok);
    EXPECT_FALSE(reader.finished());
}

TEST(SerializeDeserialize_Tests, reader_takes_any_byte_as_a_bool)
{
    const uint8_t data[3] {0, 1, 0x7F};
    deserializer::Reader reader(data, sizeof(data));
    EXPECT_FALSE(deserializer::read<bool>(reader));
    EXPECT_TRUE(deserializer::read<bool>(reader));
    EXPECT_TRUE(deserializer::read<bool>(reader));
    EXPECT_TRUE(reader.finished());
}
