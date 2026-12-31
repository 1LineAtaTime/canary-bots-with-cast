/**
 * Canary - A free and open-source MMORPG server emulator
 * Copyright (©) 2019–present OpenTibiaBR <opentibiabr@outlook.com>
 * Repository: https://github.com/opentibiabr/canary
 * License: https://github.com/opentibiabr/canary/blob/main/LICENSE
 * Contributors: https://github.com/opentibiabr/canary/graphs/contributors
 * Website: https://docs.opentibiabr.com/
 */

#include "database/database.hpp"

#include "config/configmanager.hpp"
#include "game/scheduling/dispatcher.hpp"
#include "lib/di/container.hpp"
#include "lib/logging/bot_log.hpp"
#include "lib/metrics/metrics.hpp"
#include "utils/tools.hpp"

#include <atomic>
#include <cstdlib>

#include <chrono> // dbMonoMs (JITTER FIX 2026-06-10) — explicit, don't rely on PCH

// PERF_INVESTIGATION_2026-05-24 pre-flight telemetry — log the first N sync
// DB queries that fire on the dispatcher thread. Goal: identify which Lua /
// C++ callsite is producing the hash_sparse 58.83% / pvio_socket_wait_io
// 8.06% post-stall samples. Gated by BOT_PERF_TELEMETRY=1.
namespace {
bool dbPerfTelemetryEnabled() {
	static const bool enabled = []() {
		const char* v = std::getenv("BOT_PERF_TELEMETRY");
		return v != nullptr && v[0] == '1';
	}();
	return enabled;
}

std::atomic<uint32_t> s_dispatcherStoreQueryCount{0};
std::atomic<uint32_t> s_dispatcherExecuteQueryCount{0};
constexpr uint32_t MAX_LOGGED_DISPATCHER_QUERIES = 300;

int64_t dbMonoUs() {
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<int64_t> s_dispatcherSyncDbUs { 0 };

// JITTER FIX 2026-06-10: uncapped, duration-thresholded sync-query telemetry.
// The first-300 capture above goes silent ~2h into uptime (cap exhausted by the
// 10s bot_commands poll), leaving afternoon stall windows blind. This timer fires
// for the whole process lifetime whenever a sync query issued FROM THE DISPATCHER
// THREAD takes >10ms — measured across databaseLock acquisition + the query, so
// head-of-line blocking behind a worker-thread transaction shows up here too.
struct SyncDbTimer {
	const char* kind;
	std::string_view query;
	int64_t start = 0;
	bool active = false;
	SyncDbTimer(const char* k, std::string_view q) :
		kind(k), query(q) {
		if (dbPerfTelemetryEnabled() && Dispatcher::isOnDispatcherThread()) {
			active = true;
			start = dbMonoUs();
		}
	}
	~SyncDbTimer() {
		if (!active) {
			return;
		}
		int64_t dt_us = dbMonoUs() - start;
		// Bundle 4: ALWAYS accumulate into the per-cycle dispatcher counter (drained
		// by the dispatcher loop into CYCLE_SLOW dbsync=) — many sub-10ms queries
		// convoying behind worker traffic are invisible to the threshold log below.
		s_dispatcherSyncDbUs.fetch_add(dt_us, std::memory_order_relaxed);
		if (dt_us > 10000) {
			botlog::slow(dt_us / 1000, "[DB_SYNC_SLOW] kind={} duration={}ms (incl. lock wait) query=\"{}\"",
				kind, dt_us / 1000, query.substr(0, 160));
		}
	}
};
}

void DbDispatcherStats::addSyncDbUs(int64_t us) {
	s_dispatcherSyncDbUs.fetch_add(us, std::memory_order_relaxed);
}

int64_t DbDispatcherStats::fetchResetSyncDbUs() {
	return s_dispatcherSyncDbUs.exchange(0, std::memory_order_relaxed);
}

#include <iterator>

#ifndef USE_PRECOMPILED_HEADERS
	#include <fmt/format.h>
	#include <string_view>
#endif

namespace {

	void appendInsertBaseQuery(std::string &sql, std::string_view baseQuery, bool baseHasSpace) {
		sql += baseQuery;
		if (!baseHasSpace) {
			sql.push_back(' ');
		}
	}

}

Database::~Database() {
	if (handle != nullptr) {
		mysql_close(handle);
	}
}

Database &Database::getInstance() {
	return inject<Database>();
}

bool Database::connect() {
	return connect(&g_configManager().getString(MYSQL_HOST), &g_configManager().getString(MYSQL_USER), &g_configManager().getString(MYSQL_PASS), &g_configManager().getString(MYSQL_DB), g_configManager().getNumber(SQL_PORT), &g_configManager().getString(MYSQL_SOCK));
}

bool Database::connect(const std::string* host, const std::string* user, const std::string* password, const std::string* database, uint32_t port, const std::string* sock) {
	// connection handle initialization
	handle = mysql_init(nullptr);
	if (!handle) {
		g_logger().error("Failed to initialize MySQL connection handle.");
		return false;
	}

	if (host->empty() || user->empty() || password->empty() || database->empty() || port <= 0) {
		g_logger().warn("MySQL host, user, password, database or port not provided");
	}

	// automatic reconnect
	bool reconnect = true;
	mysql_options(handle, MYSQL_OPT_RECONNECT, &reconnect);

	// Remove ssl verification
	bool ssl_enabled = false;
	mysql_options(handle, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &ssl_enabled);

	// connects to database
	if (!mysql_real_connect(handle, host->c_str(), user->c_str(), password->c_str(), database->c_str(), port, sock->c_str(), 0)) {
		g_logger().error("MySQL Error Message: {}", mysql_error(handle));
		return false;
	}
	hasConnected = true;

	DBResult_ptr result = storeQuery("SHOW VARIABLES LIKE 'max_allowed_packet'");
	if (result) {
		maxPacketSize = result->getNumber<uint64_t>("Value");
	}
	return true;
}

void Database::createDatabaseBackup(bool compress) const {
	if (!g_configManager().getBoolean(MYSQL_DB_BACKUP)) {
		return;
	}

	// Get current time for formatting
	auto now = std::chrono::system_clock::now();
	std::string formattedDate = fmt::format("{:%Y-%m-%d}", now);
	std::string formattedTime = fmt::format("{:%H-%M-%S}", now);

	// Create a backup directory based on the current date
	std::string backupDir = fmt::format("database_backup/{}/", formattedDate);
	std::filesystem::create_directories(backupDir);
	std::string backupFileName = fmt::format("{}backup_{}.sql", backupDir, formattedTime);

	// Create a temporary configuration file for MySQL credentials
	std::string tempConfigFile = "database_backup.cnf";
	std::ofstream configFile(tempConfigFile);
	if (configFile.is_open()) {
		configFile << "[client]\n";
		configFile << "user=\"" << g_configManager().getString(MYSQL_USER) << "\"\n";
		configFile << "password=\"" << g_configManager().getString(MYSQL_PASS) << "\"\n";
		configFile << "host=" << g_configManager().getString(MYSQL_HOST) << "\n";
		configFile << "port=" << g_configManager().getNumber(SQL_PORT) << "\n";
		configFile.close();
	} else {
		g_logger().error("Failed to create temporary MySQL configuration file.");
		return;
	}

	// Execute mysqldump command to create backup file
	std::string command = fmt::format(
		"mysqldump --defaults-extra-file={} {} > {}",
		tempConfigFile, g_configManager().getString(MYSQL_DB), backupFileName
	);

	int result = std::system(command.c_str());
	std::filesystem::remove(tempConfigFile);

	if (result != 0) {
		g_logger().error("Failed to create database backup using mysqldump.");
		return;
	}

	// Compress the backup file if requested
	std::string compressedFileName;
	compressedFileName = backupFileName + ".gz";
	gzFile gzFile = gzopen(compressedFileName.c_str(), "wb9");
	if (!gzFile) {
		g_logger().error("Failed to open gzip file for compression.");
		return;
	}

	std::ifstream backupFile(backupFileName, std::ios::binary);
	if (!backupFile.is_open()) {
		g_logger().error("Failed to open backup file for compression: {}", backupFileName);
		gzclose(gzFile);
		return;
	}

	std::string buffer(8192, '\0');
	while (backupFile.read(&buffer[0], buffer.size()) || backupFile.gcount() > 0) {
		gzwrite(gzFile, buffer.data(), backupFile.gcount());
	}

	backupFile.close();
	gzclose(gzFile);
	std::filesystem::remove(backupFileName);

	g_logger().info("Database backup successfully compressed to: {}", compressedFileName);

	// Delete backups older than 7 days
	auto nowTime = std::chrono::system_clock::now();
	auto sevenDaysAgo = nowTime - std::chrono::hours(7 * 24); // 7 days in hours
	for (const auto &entry : std::filesystem::directory_iterator("database_backup")) {
		if (entry.is_directory()) {
			try {
				for (const auto &file : std::filesystem::directory_iterator(entry)) {
					if (file.path().extension() == ".gz") {
						auto fileTime = std::filesystem::last_write_time(file);
						auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(fileTime - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
						auto fileTimeSystemClock = std::chrono::system_clock::time_point { sctp.time_since_epoch() };

						if (fileTimeSystemClock < sevenDaysAgo) {
							std::filesystem::remove(file);
							g_logger().info("Deleted old backup file: {}", file.path().string());
						}
					}
				}
			} catch (const std::filesystem::filesystem_error &e) {
				g_logger().error("Failed to check or delete files in backup directory: {}. Error: {}", entry.path().string(), e.what());
			}
		}
	}
}

thread_local bool Database::tls_transactionLost = false;

bool Database::beginTransaction() {
	metrics::lock_latency measureLock("database");
	databaseLock.lock(); // before BEGIN, or a query of another thread could still get into this transaction
	measureLock.stop();

	if (inTransaction) {
		// A second BEGIN would commit the first half of the open transaction.
		g_logger().error("[{}] This thread already has an open transaction", __FUNCTION__);
		databaseLock.unlock();
		return false;
	}

	tls_transactionLost = false;
	if (!executeQuery("BEGIN")) {
		databaseLock.unlock();
		return false;
	}

	inTransaction = true;
	return true;
}

bool Database::rollback() {
	std::scoped_lock lock { databaseLock };
	if (!inTransaction) {
		g_logger().error("[{}] No open transaction", __FUNCTION__);
		return false;
	}

	const bool success = mysql_rollback(handle) == 0;
	if (!success) {
		g_logger().error("Message: {}", mysql_error(handle));
	}

	endTransaction();
	return success;
}

bool Database::commit() {
	std::scoped_lock lock { databaseLock };
	if (!inTransaction) {
		g_logger().error("[{}] No open transaction", __FUNCTION__);
		return false;
	}

	bool success = !transactionLost;
	if (success && mysql_commit(handle) != 0) {
		g_logger().error("Message: {}", mysql_error(handle));
		failTransaction();
		success = false;
	}

	if (!success) {
		mysql_rollback(handle);
	}

	endTransaction();
	return success;
}

void Database::endTransaction() {
	inTransaction = false;
	transactionLost = false;
	databaseLock.unlock(); // the lock of beginTransaction()
}

bool Database::failTransaction() {
	if (!inTransaction) {
		return false;
	}

	const unsigned int error = mysql_errno(handle);
	if (error == 1213 /*ER_LOCK_DEADLOCK*/ || error == 1205 /*ER_LOCK_WAIT_TIMEOUT*/ || isRecoverableError(error)) {
		transactionLost = true;
		tls_transactionLost = true;
	}
	return true;
}

bool Database::isRecoverableError(unsigned int error) {
	return error == CR_SERVER_LOST || error == CR_SERVER_GONE_ERROR || error == CR_CONN_HOST_ERROR || error == 1053 /*ER_SERVER_SHUTDOWN*/ || error == 1927 /*ER_CONNECTION_KILLED*/ || error == CR_CONNECTION_ERROR;
}

bool Database::retryQuery(std::string_view query, int retries) {
	if (transactionLost) {
		return false;
	}

	while (retries > 0 && mysql_query(handle, query.data()) != 0) {
		g_logger().error("Query: {}", query.substr(0, 256));
		g_logger().error("MySQL error [{}]: {}", mysql_errno(handle), mysql_error(handle));
		if (failTransaction() || !isRecoverableError(mysql_errno(handle))) {
			return false;
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
		retries--;
	}
	if (retries == 0) {
		g_logger().error("Query {} failed after {} retries.", query, 10);
		return false;
	}

	return true;
}

bool Database::executeQuery(std::string_view query) {
	if (!hasConnected) {
		g_logger().error("Database not initialized!");
		return false;
	}

	// PERF telemetry: log first N sync queries from the dispatcher thread.
	if (dbPerfTelemetryEnabled() && Dispatcher::isOnDispatcherThread()) {
		uint32_t c = s_dispatcherExecuteQueryCount.fetch_add(1, std::memory_order_relaxed);
		if (c < MAX_LOGGED_DISPATCHER_QUERIES) {
			g_logger().warn("[DB_SYNC_DISPATCHER] kind=execute count={} query=\"{}\"",
				c + 1, query.substr(0, 160));
		}
	}

	g_logger().trace("Executing Query: {}", query);

	SyncDbTimer syncTimer("execute", query); // JITTER FIX: uncapped >10ms dispatcher-thread log
	metrics::lock_latency measureLock("database");
	std::scoped_lock lock { databaseLock };
	measureLock.stop();

	metrics::query_latency measure(query.substr(0, 50));
	bool success = retryQuery(query, 10);
	mysql_free_result(mysql_store_result(handle));

	return success;
}

DBResult_ptr Database::storeQuery(std::string_view query) {
	bool querySucceeded = false;
	return storeQuery(query, querySucceeded);
}

DBResult_ptr Database::storeQuery(std::string_view query, bool &querySucceeded) {
	querySucceeded = false;
	if (!hasConnected) {
		g_logger().error("Database not initialized!");
		return nullptr;
	}

	// PERF telemetry: log first N sync queries from the dispatcher thread.
	if (dbPerfTelemetryEnabled() && Dispatcher::isOnDispatcherThread()) {
		uint32_t c = s_dispatcherStoreQueryCount.fetch_add(1, std::memory_order_relaxed);
		if (c < MAX_LOGGED_DISPATCHER_QUERIES) {
			g_logger().warn("[DB_SYNC_DISPATCHER] kind=store count={} query=\"{}\"",
				c + 1, query.substr(0, 160));
		}
	}

	g_logger().trace("Storing Query: {}", query);

	SyncDbTimer syncTimer("store", query); // JITTER FIX: uncapped >10ms dispatcher-thread log
	metrics::lock_latency measureLock("database");
	std::scoped_lock lock { databaseLock };
	measureLock.stop();

	if (transactionLost) {
		return nullptr;
	}

	metrics::query_latency measure(query.substr(0, 50));
retry:
	if (mysql_query(handle, query.data()) != 0) {
		g_logger().error("Query: {}", query);
		g_logger().error("Message: {}", mysql_error(handle));
		if (failTransaction() || !isRecoverableError(mysql_errno(handle))) {
			return nullptr;
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
		goto retry;
	}

	// Retrieving results of query
	MYSQL_RES* res = mysql_store_result(handle);
	if (res != nullptr) {
		querySucceeded = true;
		DBResult_ptr result = std::make_shared<DBResult>(res);
		if (!result->hasNext()) {
			return nullptr;
		}
		return result;
	}
	return nullptr;
}

std::string Database::escapeString(const std::string &s) const {
	std::string::size_type len = s.length();
	auto length = static_cast<uint32_t>(len);
	std::string escaped = escapeBlob(s.c_str(), length);
	if (escaped.empty()) {
		g_logger().warn("Error escaping string");
	}
	return escaped;
}

std::string Database::escapeBlob(const char* s, uint32_t length) const {
	metrics::lock_latency measureLock("database");
	std::scoped_lock lock { databaseLock };
	measureLock.stop();

	size_t maxLength = (length * 2) + 1;

	std::string escaped;
	escaped.reserve(maxLength + 2);
	escaped.push_back('\'');

	if (length != 0) {
		std::string output(maxLength, '\0');
		size_t escapedLength = mysql_real_escape_string(handle, &output[0], s, length);
		output.resize(escapedLength);
		escaped.append(output);
	}

	escaped.push_back('\'');
	return escaped;
}

DBResult::DBResult(MYSQL_RES* res) {
	handle = res;

	int num_fields = mysql_num_fields(handle);

	const MYSQL_FIELD* fields = mysql_fetch_fields(handle);
	for (size_t i = 0; i < num_fields; i++) {
		listNames[fields[i].name] = i;
	}
	row = mysql_fetch_row(handle);
}

DBResult::~DBResult() {
	mysql_free_result(handle);
}

std::string DBResult::getString(const std::string &s) const {
	auto it = listNames.find(s);
	if (it == listNames.end()) {
		g_logger().error("Column '{}' does not exist in result set", s);
		return {};
	}
	if (row[it->second] == nullptr) {
		return {};
	}
	return std::string(row[it->second]);
}

const char* DBResult::getStream(const std::string &s, unsigned long &size) const {
	auto it = listNames.find(s);
	if (it == listNames.end()) {
		g_logger().error("Column '{}' doesn't exist in the result set", s);
		size = 0;
		return nullptr;
	}

	if (row[it->second] == nullptr) {
		size = 0;
		return nullptr;
	}

	size = mysql_fetch_lengths(handle)[it->second];
	return row[it->second];
}

uint8_t DBResult::getU8FromString(const std::string &string, const std::string &function) {
	auto result = static_cast<uint8_t>(std::atoi(string.c_str()));
	if (result > std::numeric_limits<uint8_t>::max()) {
		g_logger().error("[{}] Failed to get number value {} for tier table result, on function call: {}", __FUNCTION__, result, function);
		return 0;
	}

	return result;
}

int8_t DBResult::getInt8FromString(const std::string &string, const std::string &function) {
	auto result = static_cast<int8_t>(std::atoi(string.c_str()));
	if (result > std::numeric_limits<int8_t>::max()) {
		g_logger().error("[{}] Failed to get number value {} for tier table result, on function call: {}", __FUNCTION__, result, function);
		return 0;
	}

	return result;
}

size_t DBResult::countResults() const {
	return static_cast<size_t>(mysql_num_rows(handle));
}

bool DBResult::hasNext() const {
	return row != nullptr;
}

bool DBResult::next() {
	if (!handle) {
		g_logger().error("Database not initialized!");
		return false;
	}
	row = mysql_fetch_row(handle);
	return row != nullptr;
}

DBInsert::DBInsert(std::string insertQuery) :
	query(std::move(insertQuery)) {
	this->length = this->query.length();
}

bool DBInsert::addRow(std::string_view row) {
	const size_t rowLength = row.length();
	auto max_packet_size = Database::getInstance().getMaxPacketSize();
	size_t addedLength = values.empty() ? rowLength + 2 : rowLength + 3;

	if (length + addedLength > max_packet_size) {
		if (values.empty() || !execute()) {
			return false;
		}

		addedLength = rowLength + 2;
		if (length + addedLength > max_packet_size) {
			return false;
		}
	}

	length += addedLength;
	if (values.empty()) {
		values.reserve(rowLength + 2);
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	} else {
		values.reserve(values.length() + rowLength + 3);
		values.push_back(',');
		values.push_back('(');
		values.append(row);
		values.push_back(')');
	}
	return true;
}

bool DBInsert::addRow(std::ostringstream &row) {
	bool ret = addRow(row.str());
	row.str(std::string());
	return ret;
}

void DBInsert::upsert(const std::vector<std::string> &columns) {
	upsertColumns = columns;
}

bool DBInsert::execute() {
	if (values.empty()) {
		return true;
	}

	const std::string &baseQuery = this->query;
	std::string upsertQuery;

	if (!upsertColumns.empty()) {
		size_t estimatedSize = 32;
		for (const auto &column : upsertColumns) {
			estimatedSize += (column.size() * 2) + 16;
		}

		upsertQuery.reserve(estimatedSize);
		upsertQuery += " ON DUPLICATE KEY UPDATE ";
		auto upsertOutput = std::back_inserter(upsertQuery);
		for (size_t i = 0; i < upsertColumns.size(); ++i) {
			upsertOutput = fmt::format_to(upsertOutput, "`{0}` = VALUES(`{0}`)", upsertColumns[i]);
			if (i + 1 < upsertColumns.size()) {
				upsertQuery.push_back(',');
				upsertQuery.push_back(' ');
			}
		}
	}

	std::string currentBatch = values;
	const bool baseHasSpace = !baseQuery.empty() && baseQuery.back() == ' ';
	const size_t separatorSize = baseHasSpace ? 0U : 1U;
	const size_t queryPrefixSize = baseQuery.size() + separatorSize + upsertQuery.size();
	if (queryPrefixSize >= Database::MAX_QUERY_SIZE) {
		return false;
	}

	while (!currentBatch.empty()) {
		size_t cutPos = Database::MAX_QUERY_SIZE - queryPrefixSize;
		if (cutPos < currentBatch.size()) {
			cutPos = currentBatch.rfind("),(", cutPos);
			if (cutPos == std::string::npos) {
				return false;
			}
			cutPos += 2;
		} else {
			cutPos = currentBatch.size();
		}

		std::string batchValues = currentBatch.substr(0, cutPos);
		if (!batchValues.empty() && batchValues.back() == ',') {
			batchValues.pop_back();
		}
		currentBatch = currentBatch.substr(cutPos);

		std::string sql;
		sql.reserve(queryPrefixSize + batchValues.size());
		appendInsertBaseQuery(sql, baseQuery, baseHasSpace);
		sql += batchValues;
		sql += upsertQuery;

		if (!g_database().executeQuery(sql)) {
			return false;
		}
	}

	values.clear();
	length = this->query.length();
	return true;
}
