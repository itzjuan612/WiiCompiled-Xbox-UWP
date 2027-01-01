#include <cstring>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <filesystem>
#include <vector>

#include "../internal.hpp"
#include "../io.hpp"
#include "../sqlite_utils.hpp"

#include <sqlite3.h>
#include <fmt/format.h>
#if defined(AURORA_CACHE_USE_ZSTD)
#include <zstd.h>
#endif
#define XXH_STATIC_LINKING_ONLY
#include <xxhash.h>

namespace aurora::webgpu {
static Module Log("aurora::gpu::cache");

static sqlite3* db;
static sqlite3_stmt* load_stmt;
static sqlite3_stmt* store_stmt;
static bool cache_broken;
static bool reset_pending;
static bool reset_attempted;
static std::mutex cache_mutex;
static std::vector<XXH128_hash_t> cache_keys_used;
#if defined(AURORA_CACHE_USE_ZSTD)
static std::vector<uint8_t> compress_buffer;
#endif

constexpr int CACHE_SCHEMA = 2;
constexpr uint64_t MinVacuumBytes = 64ull * 1024 * 1024;

static std::filesystem::path cache_path() { return io::fs_path_from_string(g_config.cachePath) / "dawn_cache.db"; }

static void close_cache() {
  sqlite3_finalize(load_stmt);
  sqlite3_finalize(store_stmt);
  load_stmt = nullptr;
  store_stmt = nullptr;
  sqlite3_close(db);
  db = nullptr;
  cache_keys_used.clear();
}

static bool damaged(int result) {
  return result == SQLITE_CORRUPT || result == SQLITE_NOTADB;
}

static bool locked(int result) {
  return result == SQLITE_BUSY || result == SQLITE_LOCKED;
}

// reset through sqlite so another instance keeps its locks on the same file
static int reset_cache() {
  if (reset_attempted) {
    return SQLITE_ERROR;
  }
  Log.warn("Rebuilding damaged shader cache");
  sqlite3_table_column_metadata(db, "main", "cache", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  int result = sqlite3_db_config(db, SQLITE_DBCONFIG_RESET_DATABASE, 1, nullptr);
  if (result == SQLITE_OK) {
    result = sqlite::exec(db, "VACUUM");
    sqlite3_db_config(db, SQLITE_DBCONFIG_RESET_DATABASE, 0, nullptr);
  }
  if (!locked(result)) {
    reset_pending = false;
    reset_attempted = true;
  }
  return result;
}

static int check(int ret) {
  if (ret != SQLITE_OK) {
    Log.error("SQLite operation failed: {}", sqlite3_errmsg(db));
  }

  return ret;
}

static bool cache_table_compatible() {
  bool hasKey = false;
  bool hasValue = false;
  bool hasSize = false;
  bool hasCompressed = false;
  const auto ret = sqlite::exec(db, "PRAGMA table_info(cache);", [&](int, char** argv, char**) {
    if (argv[1] == nullptr) {
      return;
    }
    if (std::strcmp(argv[1], "key") == 0) {
      hasKey = true;
    } else if (std::strcmp(argv[1], "value") == 0) {
      hasValue = true;
    } else if (std::strcmp(argv[1], "size") == 0) {
      hasSize = true;
    } else if (std::strcmp(argv[1], "compressed") == 0) {
      hasCompressed = true;
    }
  });
  return ret == SQLITE_OK && hasKey && hasValue && hasSize && hasCompressed;
}

static int ensure_schema_up_to_date() {
  auto ret = sqlite::exec(db, "CREATE TABLE IF NOT EXISTS aurora_schema(value INTEGER);");

  if (ret != SQLITE_OK) {
    Log.error("Failed to create schema table: {}", sqlite3_errmsg(db));
    return ret;
  }

  bool match = false;
  auto cmd = fmt::format("SELECT * FROM aurora_schema WHERE value = {}", CACHE_SCHEMA);
  ret = sqlite::exec(db, cmd.c_str(), [&match](int, char**, char**) { match = true; }, nullptr);

  if (ret != SQLITE_OK) {
    Log.error("Failed to check schema table: {}", sqlite3_errmsg(db));
    return ret;
  }

  if (match) {
    return SQLITE_OK;
  }

  // The WinRT VFS fails DROP TABLE inside a transaction. Existing compatible cache tables
  // (including the pre-sync fork's schema 4 with last_used) keep their blobs; only an
  // incompatible table is dropped, in autocommit mode.
  const bool compatible = cache_table_compatible();
  if (!compatible) {
    ret = sqlite::exec(db, "DROP TABLE IF EXISTS cache;");
    if (ret != SQLITE_OK) {
      Log.error("Failed to drop incompatible cache table: {}", sqlite3_errmsg(db));
      return ret;
    }
  }

  sqlite::Transaction tx(db, Log, true);
  if (!tx) {
    Log.error("Failed to open schema check transaction", sqlite3_errmsg(db));
    return sqlite3_errcode(db);
  }

  cmd = compatible
            ? fmt::format("DELETE FROM aurora_schema; INSERT INTO aurora_schema VALUES ({});", CACHE_SCHEMA)
            : fmt::format(
                  R"(CREATE TABLE cache (
  key BLOB PRIMARY KEY NOT NULL,
  value BLOB NOT NULL,
  size INTEGER NOT NULL,
  compressed INTEGER NOT NULL
);
DELETE FROM aurora_schema;
INSERT INTO aurora_schema VALUES ({});)",
                  CACHE_SCHEMA);
  ret = sqlite::exec(db, cmd.c_str());

  if (ret != SQLITE_OK) {
    Log.error("Failed to update schema: {}", sqlite3_errmsg(db));
    return ret;
  }

  tx.commit();
  return SQLITE_OK;
}

static int cache_init_core() {
  Log.debug("SQLite version {}", sqlite3_libversion());

  std::string file = io::fs_path_to_string(cache_path());
  Log.debug("Using dawn cache at {}", file);
  auto ret = sqlite3_open(file.c_str(), &db);

  if (ret != SQLITE_OK) {
    Log.error("Failed to open database: {}", sqlite3_errmsg(db));
    return ret;
  }

  if (reset_pending) {
    ret = reset_cache();
    if (ret != SQLITE_OK) {
      return ret;
    }
  }

  // WAL mode + NORMAL = no need for disk syncs, consistent but not durable is fine.
  ret = sqlite::exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;");

  if (ret != SQLITE_OK) {
    Log.error("Failed to set pragmas: {}", sqlite3_errmsg(db));
    return ret;
  }

  ret = ensure_schema_up_to_date();
  if (ret != SQLITE_OK) {
    return ret;
  }

  ret = sqlite3_prepare_v3(db, "SELECT value, size, compressed FROM cache WHERE key = ?", -1, SQLITE_PREPARE_PERSISTENT,
                           &load_stmt, nullptr);

  if (ret != SQLITE_OK) {
    Log.error("Failed to prepare statement: {}", sqlite3_errmsg(db));
    return ret;
  }

  ret = sqlite3_prepare_v3(db, "REPLACE INTO cache (key, value, size, compressed) VALUES (?, ?, ?, ?)", -1,
                           SQLITE_PREPARE_PERSISTENT, &store_stmt, nullptr);

  if (ret != SQLITE_OK) {
    Log.error("Failed to prepare statement: {}", sqlite3_errmsg(db));
    return ret;
  }

  return SQLITE_OK;
}

static std::optional<uint64_t> select_uint64(const char* sql) {
  sqlite3_stmt* stmt = nullptr;
  auto ret = sqlite3_prepare_v3(db, sql, -1, 0, &stmt, nullptr);

  if (ret != SQLITE_OK) {
    Log.error("Failed to prepare statement '{}': {}", sql, sqlite3_errmsg(db));
    return std::nullopt;
  }

  std::optional<uint64_t> result;
  ret = sqlite3_step(stmt);

  if (ret == SQLITE_ROW) {
    result = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
  } else if (ret != SQLITE_DONE) {
    Log.error("Failed to execute statement '{}': {}", sql, sqlite3_errmsg(db));
  }

  sqlite3_finalize(stmt);
  return result;
}

static bool fill_used_key_table(const std::vector<XXH128_hash_t>& usedKeys) {
  auto ret = sqlite::exec(db,
                          "CREATE TEMP TABLE IF NOT EXISTS cache_keys_used ("
                          "key BLOB PRIMARY KEY NOT NULL"
                          ");"
                          "DELETE FROM cache_keys_used;");

  if (ret != SQLITE_OK) {
    Log.error("Failed to prepare dawn cache prune key table: {}", sqlite3_errmsg(db));
    return false;
  }

  sqlite3_stmt* stmt = nullptr;
  ret = sqlite3_prepare_v3(db, "INSERT OR IGNORE INTO cache_keys_used (key) VALUES (?)", -1, 0, &stmt, nullptr);

  if (ret != SQLITE_OK) {
    Log.error("Failed to prepare dawn cache prune key insert: {}", sqlite3_errmsg(db));
    return false;
  }

  for (const auto& keyHash : usedKeys) {
    ret = sqlite3_bind_blob(stmt, 1, &keyHash, sizeof(keyHash), SQLITE_TRANSIENT);

    if (ret != SQLITE_OK) {
      Log.error("Failed to bind dawn cache prune key: {}", sqlite3_errmsg(db));
      sqlite3_finalize(stmt);
      return false;
    }

    ret = sqlite3_step(stmt);

    if (ret != SQLITE_DONE) {
      Log.error("Failed to insert dawn cache prune key: {}", sqlite3_errmsg(db));
      sqlite3_finalize(stmt);
      return false;
    }

    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
  }

  sqlite3_finalize(stmt);
  return true;
}

static bool cache_init() {
  if (cache_broken) {
    return false;
  }

  if (reset_pending) {
    close_cache();
  }
  if (db) {
    return true;
  }

  int result = cache_init_core();
  if (damaged(result) && !reset_attempted) {
    close_cache();
    reset_pending = true;
    result = cache_init_core();
  }
  if (result != SQLITE_OK) {
    close_cache();
    cache_broken = !locked(result);
    return false;
  }

  Log.debug("SQLite cache init succeeded");

  return true;
}

size_t load_from_cache(void const* key, size_t keySize, void* value, size_t valueSize, void*) {
  std::lock_guard lock(cache_mutex);

  if (!cache_init()) {
    return 0;
  }

  sqlite::Transaction tx(db, Log);

  if (!tx) {
    Log.error("Failed to open load transaction");
    return 0;
  }

  const auto keyHash = XXH128(key, keySize, 0);
  check(sqlite3_bind_blob(load_stmt, 1, &keyHash, sizeof(keyHash), SQLITE_TRANSIENT));

  const auto ret = sqlite3_step(load_stmt);
  size_t foundSize;
  bool loadSucceeded = false;

  if (ret == SQLITE_ROW) {
    // Hit
    const auto foundPtr = sqlite3_column_blob(load_stmt, 0);
    foundSize = sqlite3_column_int64(load_stmt, 1);
    const bool compressed = sqlite3_column_int(load_stmt, 2) != 0;
    const auto blobSize = sqlite3_column_bytes(load_stmt, 0);
    bool validEntry = foundPtr && foundSize > 0 && foundSize <= 256u * 1024u * 1024u;

    if (!compressed) {
      validEntry = validEntry && foundSize == static_cast<size_t>(blobSize);
    }
#if defined(AURORA_CACHE_USE_ZSTD)
    else {
      const auto decodedSize = ZSTD_getFrameContentSize(foundPtr, blobSize);
      validEntry = validEntry && decodedSize == foundSize;
    }
#else
    else {
      validEntry = false;
    }
#endif
    if (!validEntry) {
      Log.warn("Ignoring invalid shader cache entry");
      sqlite3_reset(load_stmt);
      return 0;
    }

    if (value && valueSize == foundSize) {
      loadSucceeded = true;

      if (compressed) {
#if defined(AURORA_CACHE_USE_ZSTD)
        const auto compSize = sqlite3_column_bytes(load_stmt, 0);
        const auto zstdRet = ZSTD_decompress(value, valueSize, foundPtr, compSize);

        if (ZSTD_isError(zstdRet)) {
          Log.error("zstd decompression error: {}", ZSTD_getErrorName(zstdRet));
          foundSize = 0;
          loadSucceeded = false;
        } else if (zstdRet != foundSize) {
          Log.error("zstd decompression size mismatch: expected {}, got {}", foundSize, zstdRet);
          foundSize = 0;
          loadSucceeded = false;
        }
#else
        Log.error("Cache entry is zstd-compressed but zstd support is disabled");
        foundSize = 0;
        loadSucceeded = false;
#endif
      } else {
        if (foundSize != 0 && !foundPtr) {
          Log.error("Cache entry is missing raw value data");
          foundSize = 0;
          loadSucceeded = false;
        } else if (foundSize != 0) {
          std::memcpy(value, foundPtr, foundSize);
        }
      }
    }
  } else if (ret == SQLITE_DONE) {
    // Miss
    foundSize = 0;
  } else {
    Log.error("Looking up cache key failed: {}", sqlite3_errmsg(db));
    sqlite3_reset(load_stmt);
    reset_pending = damaged(ret);
    return 0;
  }

  check(sqlite3_reset(load_stmt));

  if (loadSucceeded) {
    cache_keys_used.push_back(keyHash);
  }

  return foundSize;
}

void store_to_cache(void const* key, size_t keySize, void const* value, size_t valueSize, void*) {
  std::lock_guard lock(cache_mutex);

  if (!cache_init()) {
    return;
  }

  sqlite::Transaction tx(db, Log, true);

  if (!tx) {
    Log.error("Failed to open store transaction");
    return;
  }

  const void* storedValue = value;
  sqlite3_uint64 storedValueSize = valueSize;
  int compressed = 0;
#if defined(AURORA_CACHE_USE_ZSTD)
  const auto bound = ZSTD_compressBound(valueSize);

  if (ZSTD_isError(bound)) {
    Log.error("Failed to calculate ZSTD_compressBound: {}", ZSTD_getErrorName(bound));
    return;
  }

  if (compress_buffer.size() < bound) {
    compress_buffer.resize(bound);
  }

  // validate new payloads on demand, including those too small to compress
  static const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
  if (!context || ZSTD_isError(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1))) {
    return;
  }
  const auto compressRet = ZSTD_compress2(context.get(), compress_buffer.data(), compress_buffer.size(), value, valueSize);
  if (ZSTD_isError(compressRet)) {
    Log.error("ZSTD compression error: {}", ZSTD_getErrorName(compressRet));
    return;
  }
  storedValue = compress_buffer.data();
  storedValueSize = compressRet;
  compressed = 1;
#endif

  const auto keyHash = XXH128(key, keySize, 0);
  check(sqlite3_bind_blob64(store_stmt, 1, &keyHash, sizeof(keyHash), SQLITE_TRANSIENT));
  check(
      sqlite3_bind_blob64(store_stmt, 2, storedValue, storedValueSize, compressed ? SQLITE_STATIC : SQLITE_TRANSIENT));
  check(sqlite3_bind_int64(store_stmt, 3, static_cast<sqlite3_int64>(valueSize)));
  check(sqlite3_bind_int(store_stmt, 4, compressed));

  const auto ret = sqlite3_step(store_stmt);

  sqlite3_reset(store_stmt);
  sqlite3_clear_bindings(store_stmt);
  if (ret != SQLITE_DONE) {
    Log.error("Failed to insert row: {}", sqlite3_errmsg(db));
    reset_pending = damaged(ret);
    return;
  }

  tx.commit();
  cache_keys_used.push_back(keyHash);
}

void cache_prune() {
  std::lock_guard lock(cache_mutex);

  if (!cache_init()) {
    return;
  }

  if (cache_keys_used.empty()) {
    Log.warn("Skipping Dawn cache prune because no cache keys were used");
    return;
  }

  sqlite3_int64 deletedRows = 0;
  {
    sqlite::Transaction tx(db, Log, true);

    if (!tx) {
      Log.error("Failed to open dawn cache prune transaction");
      return;
    }

    if (!fill_used_key_table(cache_keys_used)) {
      return;
    }

    const auto ret = sqlite::exec(db,
                                  "DELETE FROM cache "
                                  "WHERE NOT EXISTS ("
                                  "  SELECT 1 FROM cache_keys_used WHERE cache_keys_used.key = cache.key"
                                  ")");

    if (ret != SQLITE_OK) {
      reset_pending = damaged(ret);
      Log.error("Failed to prune dawn cache rows: {}", sqlite3_errmsg(db));
      return;
    }

    deletedRows = sqlite3_changes64(db);

    tx.commit();
  }

  if (deletedRows == 0) {
    Log.debug("Dawn cache prune completed; no stale entries found");
    return;
  }

  Log.info("Pruned {} stale Dawn cache entries", deletedRows);

  // a few large blobs can account for most of the file
  const auto freePages = select_uint64("PRAGMA freelist_count").value_or(0);
  const auto pages = select_uint64("PRAGMA page_count").value_or(0);
  const auto pageSize = select_uint64("PRAGMA page_size").value_or(0);
  if (pages && freePages * 4 >= pages && freePages * pageSize >= MinVacuumBytes) {
    if (const auto ret = sqlite::exec(db, "VACUUM;"); ret != SQLITE_OK) {
      Log.warn("Failed to vacuum dawn cache after pruning: {}", sqlite3_errmsg(db));
      return;
    }
  }

  if (const auto ret = sqlite::exec(db, "PRAGMA wal_checkpoint(TRUNCATE);"); ret != SQLITE_OK) {
    Log.warn("Failed to checkpoint dawn cache WAL: {}", sqlite3_errmsg(db));
  }
}

void cache_shutdown() {
#if defined(AURORA_CACHE_USE_ZSTD)
  compress_buffer.clear();
#endif
  close_cache();
  cache_broken = false;
  reset_pending = false;
  reset_attempted = false;
}

} // namespace aurora::webgpu
