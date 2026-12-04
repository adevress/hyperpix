#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <atomic>
#include <string>

#include "file_io.hpp"
#include "runtime.hpp"
#include "test_fixtures.hpp"

TEST_CASE("runtime: pictures are read through the dojio async path") {
  hyperpix::test::TempDir dir;
  const std::string path = dir.path + "/picture.bin";

  // larger than one read chunk (1 MiB) to exercise the chunked pread loop
  std::string payload(1'500'000, '\0');
  for (std::uint64_t i = 0; i < payload.size(); i += 1) {
    payload[i] = static_cast<char>((i * 31U) % 251U);
  }
  REQUIRE(hyperpix::write_file(path, payload).has_value());

  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 256});
  REQUIRE(engine.has_value());
  hyperpix::Runtime runtime{**engine, 1};
  REQUIRE(runtime.start());
  runtime.arm();

  std::atomic<bool> done{false};
  std::string result;
  std::string error;
  runtime.read_file_async(path, [&](hyperpix::Result<std::string> data) {
    if (data.has_value()) {
      result = std::move(*data);
    } else {
      error = data.error();
    }
    done.store(true);
  });

  for (std::uint64_t i = 0; i < 200000 && !done.load(); i += 1) {
    (**engine).process(dojio::RingEngine::ProcessMode::NonBlocking, 64);
  }
  REQUIRE(done.load());
  CHECK(error.empty());
  CHECK(result.size() == payload.size());
  CHECK(result == payload);
}

TEST_CASE("runtime: a missing file reports an error instead of hanging") {
  hyperpix::test::TempDir dir;
  auto engine = dojio::RingEngine::create(dojio::RingEngineOptions{.entries = 256});
  REQUIRE(engine.has_value());
  hyperpix::Runtime runtime{**engine, 1};
  REQUIRE(runtime.start());
  runtime.arm();

  std::atomic<bool> done{false};
  std::string error;
  runtime.read_file_async(dir.path + "/does-not-exist.bin", [&](hyperpix::Result<std::string> data) {
    if (!data.has_value()) {
      error = data.error();
    }
    done.store(true);
  });

  for (std::uint64_t i = 0; i < 200000 && !done.load(); i += 1) {
    (**engine).process(dojio::RingEngine::ProcessMode::NonBlocking, 64);
  }
  REQUIRE(done.load());
  CHECK_FALSE(error.empty());
}
