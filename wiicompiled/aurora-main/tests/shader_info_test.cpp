#include "gx/shader_info.hpp"

#include <gtest/gtest.h>

namespace aurora::gx {
TEST(ShaderInfoTest, TexgenUsesColorEvenWithoutRasterInput) {
  ShaderConfig config{};
  config.tevStageCount = 1;
  auto& stage = config.tevStages[0];
  stage.texCoordId = GX_TEXCOORD0;
  stage.texMapId = GX_TEXMAP0;
  stage.colorPass.d = GX_CC_TEXC;
  config.tcgs[1].src = GX_TG_COLOR1;
  EXPECT_TRUE(build_shader_info(config).sampledColorChannels.none());
  config.tcgs[0].src = GX_TG_COLOR0;
  EXPECT_EQ(build_shader_info(config).sampledColorChannels.to_ulong(), 1u);
  config.tcgs[0].src = GX_TG_COLOR1;
  EXPECT_EQ(build_shader_info(config).sampledColorChannels.to_ulong(), 2u);
}
} // namespace aurora::gx
