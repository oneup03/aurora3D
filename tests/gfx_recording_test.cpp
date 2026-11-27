#include <gtest/gtest.h>

#include "gfx/frame_packet.hpp"
#include "gfx/recording.hpp"
#include "gfx/texture.hpp"
#include "webgpu/gpu.hpp"

#include <algorithm>
#include <memory>
#include <vector>

namespace aurora::gfx {
namespace {

constexpr auto ColorFormat = wgpu::TextureFormat::RGBA8Unorm;
constexpr auto DepthFormat = wgpu::TextureFormat::Depth24Plus;

class GfxRecordingTest : public ::testing::Test {
protected:
  void SetUp() override {
    webgpu::g_graphicsConfig.surfaceConfiguration.format = ColorFormat;
    webgpu::g_graphicsConfig.depthFormat = DepthFormat;
    webgpu::g_graphicsConfig.msaaSamples = 1;
    webgpu::g_frameBuffer.size = {640, 480, 1};
    webgpu::g_frameBuffer.format = ColorFormat;
    webgpu::g_depthBuffer.size = {640, 480, 1};
    webgpu::g_depthBuffer.format = DepthFormat;
    detail::testing::suppress_render_worker(true);
    detail::begin_recording(frame, 0);
  }

  void TearDown() override {
    if (recordingActive) {
      if (is_offscreen()) {
        end_offscreen();
      }
      finish();
      detail::end_recording();
    }
    detail::shutdown_recording();
  }

  void seed(uint32_t width, uint32_t height) {
    detail::testing::seed_offscreen_cache(width, height, ColorFormat, DepthFormat);
  }

  void copy_current_offscreen() {
    const auto& pass = frame.renderPasses.back();
    const auto& size = pass.colorAttachments[SceneColorAttachmentIndex].size;
    auto target = std::make_shared<TextureRef>(wgpu::Texture{}, wgpu::TextureView{}, wgpu::TextureView{}, size,
                                               ColorFormat, 1, GX_TF_RGBA8);
    resolve_pass_into(std::move(target), {0, 0, static_cast<int32_t>(size.width), static_cast<int32_t>(size.height)},
                      false, false, false, {}, 1.f, GX_TF_RGBA8, GX_PF_RGBA6_Z24);
  }

  size_t count_efb_passes() const {
    return static_cast<size_t>(
        std::ranges::count_if(frame.renderPasses, [](const auto& pass) { return pass.label.starts_with("EFB"); }));
  }

  detail::FramePacket frame;
  bool recordingActive = true;
};

TEST_F(GfxRecordingTest, CreateRestoreReturnsToEfb) {
  seed(320, 180);
  begin_offscreen(320, 180);
  ASSERT_TRUE(is_offscreen());

  end_offscreen();

  EXPECT_FALSE(is_offscreen());
  ASSERT_EQ(frame.renderPasses.size(), 2u);
  EXPECT_TRUE(frame.renderPasses[0].sealed);
  EXPECT_TRUE(frame.renderPasses[0].discardable);
  EXPECT_EQ(count_efb_passes(), 1u);
}

TEST_F(GfxRecordingTest, EfbPassUsesDiscoveredSceneLayout) {
  ASSERT_FALSE(frame.renderPasses.empty());
  const auto discovered = scene_render_target_layout();
  const auto targetLayout = frame.renderPasses.front().target_layout();

  EXPECT_EQ(targetLayout.key, discovered.key);
  EXPECT_EQ(targetLayout.colorAttachmentCount, discovered.colorAttachmentCount);
  EXPECT_EQ(targetLayout.colorAttachments[SceneColorAttachmentIndex].semantic, ColorAttachmentSemantic::SceneColor);
}

TEST_F(GfxRecordingTest, CopiedOffscreenPassIsRetainedOnRestore) {
  seed(320, 180);
  begin_offscreen(320, 180);
  copy_current_offscreen();

  end_offscreen();

  ASSERT_EQ(frame.renderPasses.size(), 3u);
  EXPECT_TRUE(frame.renderPasses[0].sealed);
  EXPECT_FALSE(frame.renderPasses[0].discardable);
  EXPECT_TRUE(frame.renderPasses[0].has_consumer());
  EXPECT_TRUE(frame.renderPasses[1].sealed);
  EXPECT_TRUE(frame.renderPasses[1].discardable);
}

TEST_F(GfxRecordingTest, ReplacementRetainsCopiedPassesAndDiscardsContinuations) {
  seed(320, 180);
  seed(160, 90);
  begin_offscreen(320, 180);
  copy_current_offscreen();
  begin_offscreen(160, 90);
  copy_current_offscreen();

  end_offscreen();

  ASSERT_EQ(frame.renderPasses.size(), 5u);
  EXPECT_TRUE(frame.renderPasses[0].has_consumer());
  EXPECT_FALSE(frame.renderPasses[0].discardable);
  EXPECT_TRUE(frame.renderPasses[1].discardable);
  EXPECT_TRUE(frame.renderPasses[2].has_consumer());
  EXPECT_FALSE(frame.renderPasses[2].discardable);
  EXPECT_TRUE(frame.renderPasses[3].discardable);
  EXPECT_EQ(count_efb_passes(), 1u);
}

TEST_F(GfxRecordingTest, RepeatedUncopiedCreatesDiscardEarlierPasses) {
  seed(320, 180);
  seed(160, 90);
  begin_offscreen(320, 180);
  begin_offscreen(160, 90);
  end_offscreen();

  ASSERT_EQ(frame.renderPasses.size(), 3u);
  EXPECT_TRUE(frame.renderPasses[0].sealed);
  EXPECT_TRUE(frame.renderPasses[0].discardable);
  EXPECT_TRUE(frame.renderPasses[1].sealed);
  EXPECT_TRUE(frame.renderPasses[1].discardable);
  EXPECT_EQ(count_efb_passes(), 1u);
}

TEST_F(GfxRecordingTest, PublicCreatePassRejectsExistingOffscreenPass) {
  seed(320, 180);
  seed(160, 90);
  ASSERT_TRUE(create_pass(320, 180));

  EXPECT_FALSE(create_pass(160, 90));

  ResolvedTargets ignored;
  EXPECT_TRUE(resolve_pass({.color = false, .depth = false}, ignored));
}

TEST_F(GfxRecordingTest, FinalizedPassesAreSealedOrDeliberatelyDiscarded) {
  seed(320, 180);
  seed(160, 90);
  begin_offscreen(320, 180);
  copy_current_offscreen();
  begin_offscreen(160, 90);
  end_offscreen();
  finish();

  ASSERT_FALSE(frame.renderPasses.empty());
  for (const auto& pass : frame.renderPasses) {
    EXPECT_TRUE(pass.sealed);
    if (!pass.has_consumer() && pass.label.starts_with("Offscreen")) {
      EXPECT_TRUE(pass.discardable);
    }
  }
  detail::end_recording();
  recordingActive = false;
}

TEST_F(GfxRecordingTest, OffscreenOutsideReplayFramesNeverReplays) {
  seed(320, 180);
  begin_offscreen(320, 180, true);
  note_eye_dependent_draw();
  EXPECT_FALSE(current_pass_replays_stereo());
  end_offscreen();

  EXPECT_FALSE(frame.renderPasses.front().replayStereo);
  EXPECT_FALSE(detail::testing::offscreen_cache_contains(320, 180, 1));
}

// Single-pass stereo: the frame is recorded as a replay frame.
class GfxRecordingSinglePassTest : public GfxRecordingTest {
protected:
  void SetUp() override {
    webgpu::g_stereoSinglePass = true;
    GfxRecordingTest::SetUp();
  }

  void TearDown() override {
    GfxRecordingTest::TearDown();
    webgpu::g_stereoSinglePass = false;
  }

  void seed_both_eyes(uint32_t width, uint32_t height) {
    seed(width, height);
    detail::testing::seed_offscreen_cache(width, height, ColorFormat, DepthFormat, 1);
  }

  // Like GXCopyTex: a copy from a replayed pass gets a right-eye twin. clear
  // clears the whole target (colour, alpha and depth) for the continuation.
  void copy_current_pass(bool clear = false) {
    const auto& pass = frame.renderPasses.back();
    const auto& size = pass.colorAttachments[SceneColorAttachmentIndex].size;
    const auto make_target = [&] {
      return std::make_shared<TextureRef>(wgpu::Texture{}, wgpu::TextureView{}, wgpu::TextureView{}, size, ColorFormat,
                                          1, GX_TF_RGBA8);
    };
    TextureHandle right = current_pass_replays_stereo() ? make_target() : TextureHandle{};
    resolve_pass_into(make_target(), {0, 0, static_cast<int32_t>(size.width), static_cast<int32_t>(size.height)},
                      clear, clear, clear, {}, 1.f, GX_TF_RGBA8, GX_PF_RGBA6_Z24, std::move(right));
  }

  std::vector<const detail::RenderPass*> offscreen_passes() const {
    std::vector<const detail::RenderPass*> passes;
    for (const auto& pass : frame.renderPasses) {
      if (pass.label.starts_with("Offscreen")) {
        passes.push_back(&pass);
      }
    }
    return passes;
  }
};

TEST_F(GfxRecordingSinglePassTest, EfbPassesAlwaysReplay) {
  EXPECT_TRUE(current_pass_replays_stereo());
  seed(320, 180);
  begin_offscreen(320, 180, true);
  end_offscreen();

  EXPECT_TRUE(frame.renderPasses.back().label.starts_with("EFB"));
  EXPECT_TRUE(frame.renderPasses.back().replayStereo);
}

TEST_F(GfxRecordingSinglePassTest, SessionWithoutEyeDependentDrawsIsShared) {
  seed(320, 180);
  begin_offscreen(320, 180, true);
  EXPECT_FALSE(current_pass_replays_stereo());
  copy_current_pass();
  EXPECT_FALSE(current_pass_replays_stereo());
  copy_current_pass();
  end_offscreen();

  const auto passes = offscreen_passes();
  ASSERT_EQ(passes.size(), 3u);
  for (const auto* pass : passes) {
    EXPECT_FALSE(pass->replayStereo);
    EXPECT_FALSE(pass->resolveTargetRight);
    EXPECT_FALSE(pass->rightEyeSeed.color);
    EXPECT_FALSE(pass->rightEyeSeed.depth);
  }
  EXPECT_TRUE(passes[0]->resolveTarget);
  // Its right-eye targets are never created.
  EXPECT_FALSE(detail::testing::offscreen_cache_contains(320, 180, 1));
}

TEST_F(GfxRecordingSinglePassTest, EyeDependentDrawReplaysTheSession) {
  seed_both_eyes(320, 180);
  begin_offscreen(320, 180, true);
  note_eye_dependent_draw();
  EXPECT_TRUE(current_pass_replays_stereo());
  copy_current_pass();
  // The continuation is replayed too, with no further eye-dependent draw.
  EXPECT_TRUE(current_pass_replays_stereo());
  copy_current_pass();
  end_offscreen();

  const auto passes = offscreen_passes();
  ASSERT_EQ(passes.size(), 3u);
  for (const auto* pass : passes) {
    EXPECT_TRUE(pass->replayStereo);
    // Replayed from the session's first pass, which clears: nothing to seed.
    EXPECT_FALSE(pass->rightEyeSeed.color);
    EXPECT_FALSE(pass->rightEyeSeed.depth);
  }
  EXPECT_TRUE(passes[0]->resolveTargetRight);
  EXPECT_TRUE(passes[1]->resolveTargetRight);
}

TEST_F(GfxRecordingSinglePassTest, MidSessionReplaySeedsWhatThePassLoads) {
  seed_both_eyes(320, 180);
  begin_offscreen(320, 180, true);
  copy_current_pass();
  // The continuation loads both attachments drawn once by the first pass.
  note_eye_dependent_draw();
  EXPECT_TRUE(current_pass_replays_stereo());
  copy_current_pass();
  end_offscreen();

  const auto passes = offscreen_passes();
  ASSERT_EQ(passes.size(), 3u);
  EXPECT_FALSE(passes[0]->replayStereo);
  EXPECT_FALSE(passes[0]->resolveTargetRight);
  EXPECT_TRUE(passes[1]->replayStereo);
  EXPECT_TRUE(passes[1]->rightEyeSeed.color);
  EXPECT_TRUE(passes[1]->rightEyeSeed.depth);
  EXPECT_TRUE(passes[1]->resolveTargetRight);
  // The seed belongs to the pass that turned replayed, not its continuations.
  EXPECT_TRUE(passes[2]->replayStereo);
  EXPECT_FALSE(passes[2]->rightEyeSeed.color);
  EXPECT_FALSE(passes[2]->rightEyeSeed.depth);
}

TEST_F(GfxRecordingSinglePassTest, MidSessionReplayAfterFullClearNeedsNoSeed) {
  seed_both_eyes(320, 180);
  begin_offscreen(320, 180, true);
  copy_current_pass(true);
  note_eye_dependent_draw();
  EXPECT_TRUE(current_pass_replays_stereo());
  end_offscreen();

  const auto passes = offscreen_passes();
  ASSERT_EQ(passes.size(), 2u);
  EXPECT_FALSE(passes[0]->replayStereo);
  EXPECT_TRUE(passes[1]->replayStereo);
  EXPECT_FALSE(passes[1]->rightEyeSeed.color);
  EXPECT_FALSE(passes[1]->rightEyeSeed.depth);
}

TEST_F(GfxRecordingSinglePassTest, NextSessionStartsShared) {
  seed_both_eyes(320, 180);
  seed(160, 90);
  begin_offscreen(320, 180, true);
  note_eye_dependent_draw();
  copy_current_pass();
  begin_offscreen(160, 90, true);
  EXPECT_FALSE(current_pass_replays_stereo());
  copy_current_pass();
  end_offscreen();

  const auto passes = offscreen_passes();
  ASSERT_EQ(passes.size(), 4u);
  EXPECT_TRUE(passes[0]->replayStereo);
  EXPECT_FALSE(passes[2]->replayStereo);
  EXPECT_FALSE(passes[2]->resolveTargetRight);
  EXPECT_FALSE(detail::testing::offscreen_cache_contains(160, 90, 1));
}

TEST_F(GfxRecordingSinglePassTest, PublicCreatePassNeverReplays) {
  seed(320, 180);
  ASSERT_TRUE(create_pass(320, 180));
  note_eye_dependent_draw();
  EXPECT_FALSE(current_pass_replays_stereo());

  ResolvedTargets ignored;
  EXPECT_TRUE(resolve_pass({.color = false, .depth = false}, ignored));
  EXPECT_FALSE(detail::testing::offscreen_cache_contains(320, 180, 1));
}

} // namespace
} // namespace aurora::gfx
