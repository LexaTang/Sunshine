/**
 * @file tests/unit/platform/macos/test_touch_report.cpp
 * @brief Verify macOS touch contact tracking and HID report validation.
 */

// test includes
#include "../../../tests_common.h"

// standard includes
#include <limits>

// local includes
#include "src/platform/macos/touch_report.h"

namespace tp = platf::macos::touch;

TEST(MacOSTouchReport, KeepsClientPointerIdsIndependentAndLiftsOneFinger) {
  tp::contacts_t first;
  tp::contacts_t second;
  const auto initial = first.update(900, true, 0.25F, 0.5F, 0.0F, 0.0F);
  ASSERT_TRUE(initial);
  EXPECT_EQ(initial->count, 1);
  EXPECT_EQ(initial->contacts[0].id, 1);
  EXPECT_EQ(initial->contacts[0].x, tp::axis(0.25F));
  EXPECT_GT(initial->contacts[0].width, 0);
  EXPECT_FALSE(second.update(900, false, 0.0F, 0.0F, 0.0F, 0.0F));
  ASSERT_TRUE(second.update(900, true, 0.9F, 0.9F, 0.0F, 0.0F));

  ASSERT_TRUE(first.update(0, true, 0.8F, 0.9F, 0.0F, 0.0F));
  const auto moved = first.update(0, false, 0.7F, 0.9F, 0.0F, 0.0F);
  ASSERT_TRUE(moved);
  EXPECT_EQ(moved->count, 2);
  EXPECT_EQ(moved->contacts[1].id, 2);
  EXPECT_EQ(moved->contacts[1].x, tp::axis(0.7F));

  const auto lifted = first.release(0);
  ASSERT_TRUE(lifted);
  EXPECT_EQ(lifted->count, 2);
  EXPECT_EQ(lifted->contacts[0].id, 2);
  EXPECT_EQ(lifted->contacts[0].flags, tp::confidence);
  EXPECT_EQ(lifted->contacts[1].id, 1);
  EXPECT_EQ(lifted->contacts[1].flags, tp::finger_down);
  EXPECT_TRUE(tp::valid_report(*lifted));
  EXPECT_FALSE(first.release(0));
  EXPECT_TRUE(second.release(900));
}

TEST(MacOSTouchReport, BoundsCapacityAndReleasesAllContacts) {
  tp::contacts_t contacts;
  for (std::uint32_t id = 0; id < tp::max_contacts; ++id) {
    ASSERT_TRUE(contacts.update(id, true, -1.0F, 2.0F, 0.03F, 0.02F));
  }
  EXPECT_FALSE(contacts.update(255, true, 0.0F, 0.0F, 0.0F, 0.0F));

  const auto released = contacts.release();
  ASSERT_TRUE(released);
  EXPECT_EQ(released->count, tp::max_contacts);
  for (const auto &contact : released->contacts) {
    EXPECT_EQ(contact.flags, tp::confidence);
    EXPECT_EQ(contact.x, 0);
    EXPECT_EQ(contact.y, tp::axis_max);
  }
  EXPECT_TRUE(tp::valid_report(*released));
  EXPECT_FALSE(contacts.release());
  const auto next = contacts.update(255, true, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0);
  ASSERT_TRUE(next);
  EXPECT_EQ(next->contacts[0].id, 1);
  EXPECT_EQ(next->contacts[0].x, 0);
}

TEST(MacOSTouchReport, RejectsInvalidOrDuplicateHidContacts) {
  tp::report_t report;
  EXPECT_TRUE(tp::valid_report(report));
  report.count = tp::max_contacts + 1;
  EXPECT_FALSE(tp::valid_report(report));
  report.count = 2;
  report.contacts[0] = {tp::finger_down, 1, 0, 0, 0, 0};
  report.contacts[1] = report.contacts[0];
  EXPECT_FALSE(tp::valid_report(report));
  report.contacts[1].id = 2;
  EXPECT_TRUE(tp::valid_report(report));
  report.contacts[1].x = tp::axis_max + 1;
  EXPECT_FALSE(tp::valid_report(report));
  report.contacts[1].x = 0;
  report.contacts[1].flags = 0x80;
  EXPECT_FALSE(tp::valid_report(report));
  report.contacts[1].flags = tp::finger_down;
  report.id = 2;
  EXPECT_FALSE(tp::valid_report(report));
}
