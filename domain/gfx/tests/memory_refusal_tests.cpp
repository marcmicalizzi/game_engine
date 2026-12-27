// An allocation refused on asking (memory_refusal.h, roadmap R495; docs/subsystems/gfx.md, "An
// allocation refused, for a test"): the seam the renderer's cases refuse the accumulation's memory
// by. The first case asks the scope itself and needs no device; the second asks the device.

#include "raster_path.h"

#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/memory_refusal.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <string>
#include <thread>

using namespace engine;

namespace {

bool refused_buffer(u64 bytes) {
  gfx::MemoryAsk ask;
  ask.bytes = bytes;
  return gfx::detail::memory_refused(ask);
}

}  // namespace

TEST_CASE("gfx: a refusal scope refuses the ask it names and only on its own thread") {
  CHECK_FALSE(refused_buffer(1));  // none open
  {
    gfx::MemoryRefusalScope scope(1);
    CHECK_FALSE(refused_buffer(10));
    CHECK_FALSE(scope.refused());
    bool elsewhere = true;
    std::thread other([&elsewhere] { elsewhere = refused_buffer(99); });
    other.join();
    CHECK_FALSE(elsewhere);
    {
      gfx::MemoryRefusalScope inner;  // the innermost answers, and this one refuses nothing
      CHECK_FALSE(refused_buffer(20));
      CHECK(inner.asks().size() == 1);
    }
    CHECK(refused_buffer(30));  // the outer scope's second
    CHECK(scope.refused());
    CHECK_FALSE(refused_buffer(40));  // one ask and no more
    REQUIRE(scope.asks().size() == 3);
    CHECK(scope.asks()[0].bytes == 10);
    CHECK(scope.asks()[1].bytes == 30);
    CHECK(scope.asks()[2].bytes == 40);
  }
  CHECK_FALSE(refused_buffer(1));  // closed
}

TEST_CASE("gfx: a refused buffer or image is an error and leaves nothing on the device") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  gfx::DeviceMemoryReport before;
  REQUIRE(gfx::device_memory_report(device, before));
  gfx::BufferResource buffer;
  gfx::ImageResource image;
  const auto make_buffer = [&](std::string& error) {
    return gfx::create_buffer(device, 4096, gfx::BufferUsage::TransferDst, false, buffer, &error);
  };
  const auto make_image = [&](std::string& error) {
    return gfx::create_image_2d(device, 64, 32, gfx::Format::R16G16B16A16Sfloat,
                                gfx::ImageUsage::Storage | gfx::ImageUsage::Sampled, image, &error);
  };
  {
    gfx::MemoryRefusalScope scope(0);
    std::string error;
    CHECK_FALSE(make_buffer(error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(buffer.buffer.valid());
    CHECK(scope.refused());
  }
  {
    gfx::MemoryRefusalScope scope(1);
    std::string error;
    CHECK_MESSAGE(make_buffer(error), error);
    CHECK_FALSE(make_image(error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(image.image.valid());
    REQUIRE(scope.asks().size() == 2);
    CHECK(scope.asks()[0].bytes == 4096);
    CHECK(scope.asks()[1].width == 64);
    CHECK(scope.asks()[1].height == 32);
    error.clear();
    CHECK_MESSAGE(make_image(error), error);  // the ask after it is given
  }
  gfx::destroy_image(device, image);
  gfx::destroy_buffer(device, buffer);
  gfx::DeviceMemoryReport after;
  REQUIRE(gfx::device_memory_report(device, after));
  CHECK(after.allocation_count == before.allocation_count);
  device.destroy();
}
