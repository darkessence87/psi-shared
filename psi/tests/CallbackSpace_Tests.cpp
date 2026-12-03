
#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "psi/shared/ipc/space/CallbackSpace.h"

using namespace psi::ipc;
using namespace psi::test;

template <typename Space>
void impl_updateCallback_only_for_the_owning_call()
{
    uint8_t data[2] = {7, 7};

    auto cs = std::make_unique<Space>();

    auto idx = cs->pushCallback(3, 42);
    ASSERT_TRUE(idx.has_value());

    // Another call id, or the same call id of another client: rejected, the slot keeps waiting.
    EXPECT_FALSE(cs->updateCallback(*idx, 3, 41, data, 2));
    EXPECT_FALSE(cs->updateCallback(*idx, 4, 42, data, 2));
    EXPECT_FALSE(cs->isCallbackAvailable(*idx));

    EXPECT_TRUE(cs->updateCallback(*idx, 3, 42, data, 2));
    EXPECT_TRUE(cs->isCallbackAvailable(*idx));

    // Already answered: a second result is not written.
    EXPECT_FALSE(cs->updateCallback(*idx, 3, 42, data, 2));
}

template <typename Space>
void impl_late_result_does_not_reach_a_reused_slot()
{
    uint8_t late[1] = {1};
    uint8_t fresh[1] = {2};

    auto cs = std::make_unique<Space>();

    // Call 1 times out: the client clears its slot, call 2 reuses it.
    auto idx1 = cs->pushCallback(5, 1);
    ASSERT_TRUE(idx1.has_value());
    cs->clearCallback(*idx1);
    EXPECT_FALSE(cs->updateCallback(*idx1, 5, 1, late, 1)); // freed slot

    auto idx2 = cs->pushCallback(5, 2);
    ASSERT_TRUE(idx2.has_value());
    EXPECT_EQ(*idx2, *idx1);

    EXPECT_FALSE(cs->updateCallback(*idx2, 5, 1, late, 1)); // call 1 answers late
    EXPECT_TRUE(cs->updateCallback(*idx2, 5, 2, fresh, 1));

    auto view = cs->popCallback(*idx2);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(view->data[0], uint8_t(2));

    // Popped: the slot is free again and owned by nobody.
    EXPECT_FALSE(cs->updateCallback(*idx2, 5, 2, fresh, 1));
}

template <typename Space>
void impl_invalid_index_and_size()
{
    uint8_t data[1] = {1};

    auto cs = std::make_unique<Space>();
    auto idx = cs->pushCallback(1, 1);
    ASSERT_TRUE(idx.has_value());

    EXPECT_FALSE(cs->isCallbackAvailable(Space::QUEUE_SIZE));
    EXPECT_FALSE(cs->updateCallback(Space::QUEUE_SIZE, 1, 1, data, 1));
    EXPECT_FALSE(cs->updateCallback(*idx, 1, 1, data, uint16_t(Space::DATA_SIZE + 1)));
    EXPECT_FALSE(cs->popCallback(Space::QUEUE_SIZE).has_value());
    cs->clearCallback(Space::QUEUE_SIZE); // ignored
    EXPECT_FALSE(cs->popCallback(*idx).has_value()); // pending, no result yet
}

//
// ------------------------------------------------------------
// Tested types (defined ONCE)
// ------------------------------------------------------------
//

using CallbackSpaceCustom = CallbackSpace<8, 32>;

#define CALLBACK_TYPES(X)                                                                                              \
    X(CallbackSpaceCustom)                                                                                             \
    X(CallbackSpace_Default)                                                                                           \
    X(CallbackSpace_Q_1024_D_1024)                                                                                     \
    X(CallbackSpace_Q_1024_D_2048)                                                                                     \
    X(CallbackSpace_Q_2048_D_512)                                                                                      \
    X(CallbackSpace_Q_2048_D_1024)                                                                                     \
    X(CallbackSpace_Q_2048_D_2048)

//
// ------------------------------------------------------------
// Generic test implementations
// ------------------------------------------------------------
//

template <typename Space>
void impl_setAvailable_isAvailable()
{
    auto cs = std::make_unique<Space>();

    EXPECT_FALSE(cs->isAvailable());

    cs->setAvailable(true);
    EXPECT_TRUE(cs->isAvailable());

    cs->setAvailable(false);
    EXPECT_FALSE(cs->isAvailable());
}

template <typename Space>
void impl_pushCallback()
{
    {
        auto cs = std::make_unique<Space>();

        auto idx = cs->pushCallback(1, 1);
        ASSERT_TRUE(idx.has_value());
        EXPECT_TRUE(*idx < Space::QUEUE_SIZE);
    }

    {
        auto cs = std::make_unique<Space>();

        for (uint16_t i = 0; i < Space::QUEUE_SIZE; ++i)
            EXPECT_TRUE(cs->pushCallback(1, 1).has_value());

        EXPECT_FALSE(cs->pushCallback(1, 1).has_value());
    }
}

template <typename Space>
void impl_updateCallback()
{
    uint8_t data[4] = {1, 2, 3, 4};

    auto cs = std::make_unique<Space>();

    auto idx = cs->pushCallback(1, 1);
    ASSERT_TRUE(idx.has_value());

    EXPECT_TRUE(cs->updateCallback(*idx, 1, 1, data, 4));
    EXPECT_TRUE(cs->isCallbackAvailable(*idx));
}

template <typename Space>
void impl_popCallback()
{
    uint8_t data[3] = {9, 8, 7};

    auto cs = std::make_unique<Space>();

    auto idx = cs->pushCallback(1, 1);
    ASSERT_TRUE(idx.has_value());

    EXPECT_TRUE(cs->updateCallback(*idx, 1, 1, data, 3));

    auto view = cs->popCallback(*idx);
    ASSERT_TRUE(view.has_value());

    EXPECT_EQ(view->sz, 3);
    EXPECT_EQ(std::memcmp(view->data, data, 3), 0);
}

template <typename Space>
void impl_clearCallback()
{
    uint8_t data[2] = {5, 5};

    auto cs = std::make_unique<Space>();

    auto idx = cs->pushCallback(1, 1);
    ASSERT_TRUE(idx.has_value());

    EXPECT_TRUE(cs->updateCallback(*idx, 1, 1, data, 2));
    cs->clearCallback(*idx);

    auto view = cs->popCallback(*idx);
    EXPECT_FALSE(view.has_value());
}

template <typename Space>
void impl_isCallbackAvailable()
{
    uint8_t data[1] = {1};

    auto cs = std::make_unique<Space>();

    auto idx = cs->pushCallback(1, 1);
    ASSERT_TRUE(idx.has_value());

    EXPECT_FALSE(cs->isCallbackAvailable(*idx));

    EXPECT_TRUE(cs->updateCallback(*idx, 1, 1, data, 1));
    EXPECT_TRUE(cs->isCallbackAvailable(*idx));
}

//
// ------------------------------------------------------------
// Test wrappers
// ------------------------------------------------------------
//

#define GENERATE_TESTS(space)                                                                                          \
    TEST(space##_Tests, setAvailable_isAvailable)                                                                      \
    {                                                                                                                  \
        impl_setAvailable_isAvailable<space>();                                                                        \
    };                                                                                                                 \
    TEST(space##_Tests, pushCallback)                                                                                  \
    {                                                                                                                  \
        impl_pushCallback<space>();                                                                                    \
    };                                                                                                                 \
    TEST(space##_Tests, updateCallback)                                                                                \
    {                                                                                                                  \
        impl_updateCallback<space>();                                                                                  \
    };                                                                                                                 \
    TEST(space##_Tests, popCallback)                                                                                   \
    {                                                                                                                  \
        impl_popCallback<space>();                                                                                     \
    };                                                                                                                 \
    TEST(space##_Tests, clearCallback)                                                                                 \
    {                                                                                                                  \
        impl_clearCallback<space>();                                                                                   \
    };                                                                                                                 \
    TEST(space##_Tests, updateCallback_only_for_the_owning_call)                                                       \
    {                                                                                                                  \
        impl_updateCallback_only_for_the_owning_call<space>();                                                         \
    }                                                                                                                  \
    TEST(space##_Tests, late_result_does_not_reach_a_reused_slot)                                                      \
    {                                                                                                                  \
        impl_late_result_does_not_reach_a_reused_slot<space>();                                                        \
    }                                                                                                                  \
    TEST(space##_Tests, invalid_index_and_size)                                                                        \
    {                                                                                                                  \
        impl_invalid_index_and_size<space>();                                                                          \
    }                                                                                                                  \
    TEST(space##_Tests, isCallbackAvailable)                                                                           \
    {                                                                                                                  \
        impl_isCallbackAvailable<space>();                                                                             \
    };

CALLBACK_TYPES(GENERATE_TESTS)
