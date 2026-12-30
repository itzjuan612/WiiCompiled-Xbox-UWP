#include <gtest/gtest.h>

#include "../cmake/libusb/windows_device_filter.h"

TEST(WindowsDeviceFilter, SkipsFailedDescriptors) {
  EXPECT_TRUE(aurora_failed_usb_descriptor(R"(USB\VID_0000&PID_0002\5&123&0&2)"));
  EXPECT_TRUE(aurora_failed_usb_descriptor(R"(usb\vid_0000&pid_0002\1)"));
}

TEST(WindowsDeviceFilter, KeepsControllersAndOtherDevices) {
  EXPECT_FALSE(aurora_failed_usb_descriptor(R"(USB\VID_057E&PID_0337\1)"));
  EXPECT_FALSE(aurora_failed_usb_descriptor(R"(USB\VID_057E&PID_0330\1)"));
  EXPECT_FALSE(aurora_failed_usb_descriptor(R"(USB\VID_0001&PID_0002\1)"));
  EXPECT_FALSE(aurora_failed_usb_descriptor(R"(USB\VID_0000&PID_00020\1)"));
  EXPECT_FALSE(aurora_failed_usb_descriptor(R"(HID\VID_0000&PID_0002\1)"));
  EXPECT_FALSE(aurora_failed_usb_descriptor(""));
}
