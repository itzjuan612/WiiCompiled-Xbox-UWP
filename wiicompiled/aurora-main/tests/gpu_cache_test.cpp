#include "internal.hpp"
#include "io.hpp"
#include "webgpu/gpu.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sqlite3.h>

namespace aurora::webgpu {
namespace {
class GpuCacheTest : public ::testing::Test {
protected:
  const std::filesystem::path dir = std::filesystem::temp_directory_path() /
      ("aurora-cache-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const std::string path = io::fs_path_to_string(dir);
  const std::string file = io::fs_path_to_string(dir / "dawn_cache.db");
  const char* previous = g_config.cachePath;
  static constexpr char key[] = "shader";
  static constexpr char value[] = "test data";

  bool created = false;

  void SetUp() override {
    created = std::filesystem::create_directory(dir);
    ASSERT_TRUE(created);
    g_config.cachePath = path.c_str();
  }

  void TearDown() override {
    cache_shutdown();
    g_config.cachePath = previous;
    if (created) std::filesystem::remove_all(dir);
  }

  void Store() { store_to_cache(key, sizeof(key), value, sizeof(value), nullptr); }

  size_t Load() {
    char out[sizeof(value)]{};
    const auto size = load_from_cache(key, sizeof(key), out, sizeof(out), nullptr);
    if (size) {
      EXPECT_EQ(std::memcmp(out, value, sizeof(value)), 0);
    }
    return size;
  }

  void Exec(const char* sql) {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(file.c_str(), &db), SQLITE_OK);
    EXPECT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_EQ(sqlite3_close(db), SQLITE_OK);
  }

  void DamageSecondPage() {
    std::fstream stream(dir / "dawn_cache.db", std::ios::in | std::ios::out | std::ios::binary);
    stream.seekp(4096);
    stream.put('!');
    stream.close();
    ASSERT_TRUE(stream);
  }

  void LoadWhileLocked() {
    sqlite3* writer = nullptr;
    ASSERT_EQ(sqlite3_open(file.c_str(), &writer), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(writer, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_EQ(Load(), 0u);
    EXPECT_EQ(sqlite3_close(writer), SQLITE_OK);
  }
};

TEST_F(GpuCacheTest, RebuildsDamagedFile) {
  std::ofstream(dir / "dawn_cache.db", std::ios::binary) << "not a database file";
  EXPECT_EQ(Load(), 0u);
  Store();
  EXPECT_EQ(Load(), sizeof(value));
}

TEST_F(GpuCacheTest, RebuildsDamagedSchemaPage) {
  Exec("PRAGMA page_size=4096; CREATE TABLE aurora_schema(value INTEGER); INSERT INTO aurora_schema VALUES(2)");
  DamageSecondPage();
  Store();
  EXPECT_EQ(Load(), sizeof(value));
}

TEST_F(GpuCacheTest, RetriesWhenWriterReleasesLock) {
  Store();
  cache_shutdown();
  LoadWhileLocked();
  EXPECT_EQ(Load(), sizeof(value));
}

TEST_F(GpuCacheTest, RetriesDamagedCacheResetAfterWriterReleasesLock) {
  // damage the cache table so opening succeeds but the first lookup fails
  Exec("PRAGMA page_size=4096;"
       "CREATE TABLE cache(key BLOB PRIMARY KEY, value BLOB, size INTEGER, compressed INTEGER) WITHOUT ROWID;"
       "CREATE TABLE aurora_schema(value INTEGER); INSERT INTO aurora_schema VALUES(2)");
  DamageSecondPage();
  EXPECT_EQ(Load(), 0u);
  LoadWhileLocked();
  Store();
  EXPECT_EQ(Load(), sizeof(value));
}

TEST_F(GpuCacheTest, ReadsLegacyRawEntries) {
  Store();
  Exec("UPDATE cache SET value=x'74657374206461746100', compressed=0");
  EXPECT_EQ(Load(), sizeof(value));
}

TEST_F(GpuCacheTest, StoreCanRecoverAfterStatementFailure) {
  ASSERT_EQ(Load(), 0u);
  Exec("CREATE TRIGGER reject BEFORE INSERT ON cache BEGIN SELECT RAISE(FAIL,'blocked'); END");
  store_to_cache("other", 6, value, sizeof(value), nullptr);
  EXPECT_EQ(Load(), 0u);
  Exec("DROP TRIGGER reject");
  Store();
  EXPECT_EQ(Load(), sizeof(value));
}

#ifdef AURORA_CACHE_USE_ZSTD
TEST_F(GpuCacheTest, RejectsChangedPayloadWithSameSize) {
  Store();
  ASSERT_EQ(Load(), sizeof(value));
  Exec("UPDATE cache SET value=CAST(substr(value,1,length(value)-1) || "
       "CASE WHEN substr(value,-1)=x'00' THEN x'01' ELSE x'00' END AS BLOB)");
  EXPECT_EQ(Load(), 0u);
  Store();
  EXPECT_EQ(Load(), sizeof(value));
}
#endif
} // namespace
} // namespace aurora::webgpu
