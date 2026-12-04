#include <oyama/storage/storage.h>
#include <oyama/storage/secret.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

using oyama::storage::Connection;
using oyama::storage::ConnectionConfig;
using oyama::storage::Mode;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

template <typename T>
void check_equal(const T& actual, const T& expected, const std::string& message) {
    if (!(actual == expected)) {
        std::cerr << "FAIL: " << message << " (actual=" << actual
                  << ", expected=" << expected << ")\n";
        ++failures;
    }
}

oyama::fs::path make_temp_dir() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto path = oyama::fs::temp_directory_path() /
                ("oyama-storage-test-" + std::to_string(stamp));
    oyama::fs::create_directories(path);
    return path;
}

void write_file(const oyama::fs::path& path, oyama::string_view contents) {
    std::ofstream out(path, std::ios::binary);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
}

void test_error_hierarchy() {
    bool vault_caught = false;
    bool codec_caught = false;
    bool legacy_caught = false;
    try {
        throw oyama::storage::VaultError(1, "vault failure");
    } catch (const oyama::storage::Error&) {
        vault_caught = true;
    } catch (...) {
    }
    try {
        throw oyama::storage::VaultCodecError("kind", "id", "field", "codec");
    } catch (const oyama::storage::Error&) {
        codec_caught = true;
    } catch (...) {
    }
    try {
        throw oyama::storage::LegacyMigrationError(
            "kind", "id", "field", "legacy");
    } catch (const oyama::storage::Error&) {
        legacy_caught = true;
    } catch (...) {
    }
    check(vault_caught, "VaultError is a storage Error");
    check(codec_caught, "VaultCodecError is a storage Error");
    check(legacy_caught, "LegacyMigrationError is a storage Error");
}

void test_mode_round_trip() {
    check(oyama::storage::to_string(Mode::Transfem) == "transfem",
          "transfem serializes");
    check(oyama::storage::to_string(Mode::Transmasc) == "transmasc",
          "transmasc serializes");
    check(oyama::storage::parse_mode("transfem") == Mode::Transfem,
          "transfem parses");
    check(oyama::storage::parse_mode("transmasc") == Mode::Transmasc,
          "transmasc parses");
    check(!oyama::storage::parse_mode("other").has_value(),
          "unknown mode is rejected");
}

void test_uuid_generation() {
    const std::string id = oyama::storage::generate_uuid_v4();
    check(id.size() == 36, "UUID has 36 characters");
    check(id[8] == '-' && id[13] == '-' && id[18] == '-' && id[23] == '-',
          "UUID has hyphen positions");
    check(id[14] == '4', "UUID version is 4");
    check(id[19] == '8' || id[19] == '9' || id[19] == 'a' || id[19] == 'b',
          "UUID variant bits are RFC 4122");
    check(oyama::storage::is_uuid(id), "generated UUID validates");
    check(!oyama::storage::is_uuid("not-a-uuid"), "garbage is not a UUID");
    check(id != oyama::storage::generate_uuid_v4(), "UUIDs differ");
}

void test_secret_wipe() {
    std::string secret(256, 'x');
    const std::size_t size = secret.size();
    const char* storage = secret.data();
    oyama::storage::wipe_string(secret);
    check(secret.empty(), "secret is cleared");
    bool zeroed = true;
    for (std::size_t index = 0; index < size; ++index) {
        if (storage[index] != '\0') {
            zeroed = false;
        }
    }
    check(zeroed, "all secret bytes are zeroed before clear");
}

void test_socket_discovery() {
    const char* old_socket = std::getenv("OYAMA_PG_SOCKET");
    const std::string saved_socket = old_socket != nullptr ? old_socket : "";
    const bool had_socket = old_socket != nullptr;
    const char* old_pghost = std::getenv("PGHOST");
    const std::string saved_pghost = old_pghost != nullptr ? old_pghost : "";
    const bool had_pghost = old_pghost != nullptr;

    const auto dir = make_temp_dir();
    const int port = 50000 + (::getpid() % 10000);
    (void)setenv("OYAMA_PG_SOCKET", dir.c_str(), 1);
    (void)unsetenv("PGHOST");

    const auto dirs = ConnectionConfig::candidate_socket_dirs(port);
    check(std::find(dirs.begin(), dirs.end(), "/tmp") == dirs.end(),
          "socket candidates exclude /tmp");

    const std::string name = ".s.PGSQL." + std::to_string(port);
    write_file(dir / name, "not a socket");
    check(!ConnectionConfig::find_socket_dir(port).has_value(),
          "a regular file is not a socket");
    (void)oyama::fs::remove(dir / name);

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(fd >= 0, "test socket created");
    if (fd >= 0) {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const std::string path = (dir / name).string();
        std::snprintf(address.sun_path, sizeof(address.sun_path), "%s",
                      path.c_str());
        check(::bind(fd, reinterpret_cast<sockaddr*>(&address),
                     sizeof(address)) == 0,
              "test socket bound");
        const auto found = ConnectionConfig::find_socket_dir(port);
        check(found.has_value() && *found == dir.string(),
              "a Unix socket is accepted");
        (void)::close(fd);
    }
    if (had_socket) {
        (void)setenv("OYAMA_PG_SOCKET", saved_socket.c_str(), 1);
    } else {
        (void)unsetenv("OYAMA_PG_SOCKET");
    }
    if (had_pghost) {
        (void)setenv("PGHOST", saved_pghost.c_str(), 1);
    } else {
        (void)unsetenv("PGHOST");
    }
    oyama::fs::remove_all(dir);
}

void test_migration_discovery() {
    const auto dir = make_temp_dir();
    write_file(dir / "0002_second.sql", "SELECT 2;\n");
    write_file(dir / "0001_first.sql", "SELECT 1;\n");

    oyama::storage::MigrationRunner runner(dir);
    const auto migrations = runner.load();
    check_equal(migrations.size(), std::size_t{2}, "two migrations load");
    check_equal(migrations[0].version, 1, "migrations sort by version");
    check(migrations[0].name == "first", "migration name is parsed");
    check(migrations[0].checksum.size() == 16, "checksum is 16 hex characters");
    check(migrations[0].checksum != migrations[1].checksum,
          "different SQL has different checksums");

    write_file(dir / "0001_duplicate.sql", "SELECT 3;\n");
    bool duplicate_rejected = false;
    try {
        (void)runner.load();
    } catch (const oyama::storage::Error&) {
        duplicate_rejected = true;
    }
    check(duplicate_rejected, "duplicate migration versions are rejected");

    oyama::fs::remove_all(dir);
}

void test_migration_rejects_bad_files() {
    const auto dir = make_temp_dir();

    write_file(dir / "0001_empty.sql", "   \n");
    bool empty_rejected = false;
    try {
        (void)oyama::storage::MigrationRunner(dir).load();
    } catch (const oyama::storage::Error&) {
        empty_rejected = true;
    }
    check(empty_rejected, "empty migrations are rejected");

    oyama::fs::remove(dir / "0001_empty.sql");
    write_file(dir / "one_bad.sql", "SELECT 1;\n");
    bool name_rejected = false;
    try {
        (void)oyama::storage::MigrationRunner(dir).load();
    } catch (const oyama::storage::Error&) {
        name_rejected = true;
    }
    check(name_rejected, "malformed migration names are rejected");

    oyama::fs::remove_all(dir);
}

void test_migration_missing_directory() {
    bool rejected = false;
    try {
        (void)oyama::storage::MigrationRunner(
            oyama::fs::path("/nonexistent/oyama-migrations"))
            .load();
    } catch (const oyama::storage::Error&) {
        rejected = true;
    }
    check(rejected, "missing migration directory is rejected");
}

void test_migration_directory_permissions() {
    const auto dir = make_temp_dir();
    write_file(dir / "0001_first.sql", "SELECT 1;\n");
    oyama::fs::permissions(dir, oyama::fs::perms::owner_all |
                                    oyama::fs::perms::group_write |
                                    oyama::fs::perms::others_write);
    bool rejected = false;
    try {
        (void)oyama::storage::MigrationRunner(dir).load();
    } catch (const oyama::storage::Error&) {
        rejected = true;
    }
    check(rejected, "group/world-writable migration directory is rejected");

    oyama::fs::permissions(dir, oyama::fs::perms::owner_all);
    check_equal(oyama::storage::MigrationRunner(dir).load().size(),
                std::size_t{1}, "private migration directory loads");

    oyama::fs::permissions(dir, oyama::fs::perms::owner_all |
                                    oyama::fs::perms::group_read |
                                    oyama::fs::perms::group_exec |
                                    oyama::fs::perms::others_read |
                                    oyama::fs::perms::others_exec);
    check_equal(oyama::storage::MigrationRunner(dir).load().size(),
                std::size_t{1}, "0755 owner migration directory loads");
    oyama::fs::remove_all(dir);
}

void test_config_file_security() {
    const auto dir = make_temp_dir();
    const auto path = dir / "config";
    oyama::storage::AppConfig config;
    config.backend = oyama::storage::Backend::Managed;
    config.socket_dir = (dir / "socket").string();
    config.data_dir = (dir / "pgdata").string();
    config.port = 5432;
    config.dbname = "oyama_hrt";
    config.user = "tester";
    oyama::storage::save_app_config(config, path);
    check(oyama::storage::load_app_config(path).has_value(),
          "private config file loads");

    const auto real = dir / "config.real";
    oyama::fs::rename(path, real);
    oyama::fs::create_symlink(real, path);
    bool symlink_rejected = false;
    try {
        (void)oyama::storage::load_app_config(path);
    } catch (const oyama::storage::Error&) {
        symlink_rejected = true;
    }
    check(symlink_rejected, "symlinked config file is rejected");
    oyama::fs::remove(path);
    oyama::fs::rename(real, path);

    oyama::fs::permissions(path, oyama::fs::perms::owner_read |
                                    oyama::fs::perms::owner_write |
                                    oyama::fs::perms::group_read |
                                    oyama::fs::perms::others_read);
    bool loose_rejected = false;
    try {
        (void)oyama::storage::load_app_config(path);
    } catch (const oyama::storage::Error&) {
        loose_rejected = true;
    }
    check(loose_rejected, "group/world-readable config file is rejected");

    oyama::fs::permissions(path, oyama::fs::perms::owner_read |
                                    oyama::fs::perms::owner_write);
    check(oyama::storage::load_app_config(path).has_value(),
          "0600 config file loads");
    oyama::fs::remove_all(dir);
}

void test_migration_directory_symlink() {
    const auto dir = make_temp_dir();
    write_file(dir / "0001_first.sql", "SELECT 1;\n");
    const auto link = dir / "migrations-link";
    oyama::fs::create_directory_symlink(dir, link);
    bool rejected = false;
    try {
        (void)oyama::storage::MigrationRunner(link).load();
    } catch (const oyama::storage::Error&) {
        rejected = true;
    }
    check(rejected, "symlinked migration directory is rejected");
    oyama::fs::remove_all(dir);
}

oyama::fs::path migrations_dir() {
#ifdef OYAMA_TEST_MIGRATIONS_DIR
    return oyama::fs::path(OYAMA_TEST_MIGRATIONS_DIR);
#else
    return oyama::fs::path("storage/migrations");
#endif
}

struct SchemaGuard {
    Connection& connection;
    std::string schema;
    bool active = true;

    ~SchemaGuard() {
        if (!active) {
            return;
        }
        try {
            (void)connection.exec(
                "DROP SCHEMA " + connection.quote_identifier(schema) + " CASCADE");
            (void)connection.exec("SET search_path TO public");
        } catch (const std::exception& error) {
            std::cerr << "warning: could not drop test schema: "
                      << error.what() << '\n';
        }
    }
};

void test_migration_guard(Connection& connection) {
    const auto dir = make_temp_dir();
    const std::string schema =
        "oyama_mig_" + std::to_string(::getpid()) + "_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    (void)connection.exec("CREATE SCHEMA " +
                          connection.quote_identifier(schema));
    SchemaGuard guard{connection, schema};
    (void)connection.exec("SET search_path TO " +
                          connection.quote_identifier(schema));

    write_file(dir / "0001_probe.sql", "CREATE TABLE probe (id integer);\n");
    oyama::storage::MigrationRunner runner(dir);
    check_equal(runner.apply(connection).size(), std::size_t{1},
                "temporary migration applies");

    write_file(dir / "0001_probe.sql", "CREATE TABLE probe (id bigint);\n");
    bool checksum_rejected = false;
    try {
        (void)runner.apply(connection);
    } catch (const oyama::storage::Error&) {
        checksum_rejected = true;
    }
    check(checksum_rejected, "changed applied migration is rejected");
    const auto status = runner.status(connection);
    check_equal(status.size(), std::size_t{1}, "temporary status has one row");
    check(status[0].applied, "temporary migration is applied");
    check(!status[0].checksum_matches,
          "temporary status reports the checksum mismatch");

    oyama::fs::remove(dir / "0001_probe.sql");
    bool missing_rejected = false;
    try {
        (void)runner.apply(connection);
    } catch (const oyama::storage::Error&) {
        missing_rejected = true;
    }
    check(missing_rejected, "missing applied migration is rejected");

    oyama::fs::remove_all(dir);
}

void run_integration_checks(Connection& connection) {
    const std::string schema =
        "oyama_test_" + std::to_string(::getpid()) + "_" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    (void)connection.exec("CREATE SCHEMA " +
                          connection.quote_identifier(schema));
    SchemaGuard guard{connection, schema};
    (void)connection.exec("SET search_path TO " +
                          connection.quote_identifier(schema));

    oyama::storage::MigrationRunner runner(migrations_dir());
    const auto first = runner.apply(connection);
    check_equal(first.size(), std::size_t{3}, "initial migrations apply");
    check_equal(runner.current_version(connection), 3,
                "schema version is 3");
    check(runner.apply(connection).empty(), "second migrate is a no-op");

    const auto status = runner.status(connection);
    check_equal(status.size(), std::size_t{3}, "three migrations are reported");
    check(status[0].applied && status[1].applied && status[2].applied,
          "all migrations are applied");
    check(status[0].checksum_matches && status[1].checksum_matches &&
              status[2].checksum_matches,
          "applied checksums match");

    test_migration_guard(connection);
}

void test_integration() {
    const char* socket = std::getenv("OYAMA_TEST_PG_SOCKET");
    const char* dbname = std::getenv("OYAMA_TEST_PG_DB");
    if (socket == nullptr || *socket == '\0' || dbname == nullptr ||
        *dbname == '\0') {
        std::cout << "SKIP: set OYAMA_TEST_PG_SOCKET and OYAMA_TEST_PG_DB "
                     "to run PostgreSQL integration checks\n";
        return;
    }

    ConnectionConfig config;
    config.socket_dir = socket;
    config.dbname = dbname;
    if (const char* user = std::getenv("OYAMA_TEST_PG_USER");
        user != nullptr && *user != '\0') {
        config.user = user;
    }
    if (const char* port = std::getenv("OYAMA_TEST_PG_PORT");
        port != nullptr && *port != '\0') {
        config.port = std::stoi(port);
    }

    Connection connection(config);
    run_integration_checks(connection);
}

}  // namespace

int main() {
    try {
        test_mode_round_trip();
        test_error_hierarchy();
        test_uuid_generation();
        test_secret_wipe();
        test_socket_discovery();
        test_migration_discovery();
        test_migration_rejects_bad_files();
        test_migration_missing_directory();
        test_migration_directory_permissions();
        test_migration_directory_symlink();
        test_config_file_security();
        test_integration();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: unexpected exception: " << error.what() << '\n';
        return 1;
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "storage_test: ok\n";
    return 0;
}
