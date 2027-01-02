// SPDX-License-Identifier: GPL-3.0-only
//
// Copyright (C) 2024-2026 Momoku contributors
//
// This file is part of Momoku.
//
// Momoku is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 3 of the License.
//
// Momoku is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Momoku. If not, see <https://www.gnu.org/licenses/>.

#include "db/database.h"
#include "position.h"

#include <lz4frame.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#if !defined(__EMSCRIPTEN__)
#include <iconv.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif
#endif

namespace Database {

namespace {

constexpr uint32_t LZ4_FRAME_MAGIC = 0x184D2204u;
constexpr std::string_view UTF8_METADATA = "charset=\"UTF-8\"";

Key cache_key(const Position& pos, Rule rule) {
	return pos.key() ^ (static_cast<uint64_t>(rule) * 0x9e3779b97f4a7c15ULL);
}

bool is_manual_control_label(DBLabel label) {
	label = normalize_label(label);
	return label == LABEL_BLOCKMOVE || label == LABEL_FORCEMOVE;
}

bool is_valid_key(const DBKey& key) {
	if (static_cast<uint8_t>(key.rule) >= static_cast<uint8_t>(Rule::RULE_NB))
		return false;
	if (key.boardWidth <= 0 || key.boardHeight <= 0 || key.boardWidth > DB_MAX_BOARD_SIZE ||
		key.boardHeight > DB_MAX_BOARD_SIZE)
		return false;
	if (key.sideToMove != P1 && key.sideToMove != P2)
		return false;
	const size_t total = key.num_stones();
	if (key.stones.size() != total || total > static_cast<size_t>(key.boardWidth * key.boardHeight))
		return false;
	std::array<bool, DB_MAX_BOARD_SIZE * DB_MAX_BOARD_SIZE> occupied{};
	for (const StonePos& p : key.stones) {
		if (p.x < 0 || p.y < 0 || p.x >= key.boardWidth || p.y >= key.boardHeight)
			return false;
		const size_t idx = static_cast<size_t>(p.x * key.boardHeight + p.y);
		if (occupied[idx])
			return false;
		occupied[idx] = true;
	}
	return true;
}

int label_compare(DBLabel lhs, DBLabel rhs) {
	lhs = normalize_label(lhs);
	rhs = normalize_label(rhs);
	if (lhs == rhs)
		return 0;
	const bool lhsDet = is_determined_label(lhs);
	const bool rhsDet = is_determined_label(rhs);
	if (lhsDet && !rhsDet)
		return 1;
	if (rhsDet)
		return -1; // Never silently flip one determined outcome (W/L/D) into a contradicting one.
	return 0;
}

int mate_rank(const DBRecord& r) {
	// Prefer shorter mates (larger |value| near DB_VALUE_MATE = 30000);
	// break ties in favor of BOUND_EXACT (matches Rapfi dbclient.cpp).
	return std::abs(int(r.value)) * 2 + (r.bound() == BOUND_EXACT ? 1 : 0);
}

int depth_bound_rank(const DBRecord& r, int exactBias, int depthBoundBias) {
	const Bound b = r.bound();
	if (b == BOUND_NONE)
		return -10000;
	return r.depth() + (exactBias - std::min(depthBoundBias, 0)) * (b == BOUND_EXACT ? 1 : 0);
}

DBRecord normalized_record(DBRecord rec) {
	if (rec.label == LABEL_NULL) {
		if (!rec.text.empty()) {
			rec.label = LABEL_NONE;
		} else {
			rec.value = 0;
			rec.depthbound = 0;
		}
	}
	return rec;
}

bool is_pure_ascii(std::string_view text) {
	for (unsigned char c : text) {
		if (c >= 0x80)
			return false;
	}
	return true;
}

/// Convert legacy non-UTF-8 Yixin DB comments (GBK/CP936) to UTF-8.
std::string legacy_cp_to_utf8(std::string_view raw) {
	if (raw.empty() || is_pure_ascii(raw))
		return std::string(raw);
#ifdef _WIN32
	auto convertWithCp = [&](UINT cp, DWORD flags) -> std::string {
		const int wideLen = MultiByteToWideChar(cp, flags, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
		if (wideLen <= 0)
			return {};
		std::wstring wide(static_cast<size_t>(wideLen), L'\0');
		if (MultiByteToWideChar(cp, flags, raw.data(), static_cast<int>(raw.size()), wide.data(), wideLen) <= 0)
			return {};
		const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
		if (utf8Len <= 0)
			return {};
		std::string utf8(static_cast<size_t>(utf8Len), '\0');
		if (WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, utf8.data(), utf8Len, nullptr, nullptr) <= 0)
			return {};
		return utf8;
	};
	if (std::string out = convertWithCp(936, MB_ERR_INVALID_CHARS); !out.empty())
		return out;
	if (std::string out = convertWithCp(CP_ACP, 0); !out.empty())
		return out;
	return std::string(raw);
#elif !defined(__EMSCRIPTEN__)
	iconv_t cd = iconv_open("UTF-8", "GB18030");
	if (cd == reinterpret_cast<iconv_t>(-1))
		cd = iconv_open("UTF-8", "GBK");
	if (cd == reinterpret_cast<iconv_t>(-1))
		return std::string(raw);

	std::string inBuf(raw);
	char* inPtr = inBuf.data();
	size_t inLeft = inBuf.size();
	std::string out;
	out.reserve(raw.size() * 2);
	std::array<char, 4096> chunk{};
	bool ok = true;
	while (inLeft > 0) {
		char* outPtr = chunk.data();
		size_t outLeft = chunk.size();
		const size_t rc = iconv(cd, &inPtr, &inLeft, &outPtr, &outLeft);
		out.append(chunk.data(), chunk.size() - outLeft);
		if (rc == static_cast<size_t>(-1)) {
			if (errno == E2BIG)
				continue;
			ok = false;
			break;
		}
	}
	iconv_close(cd);
	return ok ? out : std::string(raw);
#else
	return std::string(raw);
#endif
}

StonePos apply_transform(StonePos p, int w, int h, int trans) {
	// Square boards support all 8 D4 symmetries; rectangular boards support 4 reflections.
	switch (trans) {
	default:
	case 0:
		return p;
	case 1:
		return {int8_t(w - 1 - p.x), p.y};
	case 2:
		return {p.x, int8_t(h - 1 - p.y)};
	case 3:
		return {int8_t(w - 1 - p.x), int8_t(h - 1 - p.y)};
	case 4:
		return {p.y, p.x};
	case 5:
		return {int8_t(h - 1 - p.y), p.x};
	case 6:
		return {p.y, int8_t(w - 1 - p.x)};
	case 7:
		return {int8_t(h - 1 - p.y), int8_t(w - 1 - p.x)};
	}
}

/// Fixed-memory streaming LZ4 frame input streambuf.
class Lz4InputStreamBuf final : public std::streambuf {
	static constexpr size_t CHUNK_SIZE = 65536;
	std::istream& src;
	LZ4F_dctx* dctx = nullptr;
	std::vector<char> inBuf;
	std::vector<char> outBuf;
	size_t inPos = 0;
	size_t inLen = 0;
	bool frameComplete = false;
	bool failed = false;
	std::string errorMsg;

  public:
	explicit Lz4InputStreamBuf(std::istream& s) : src(s), inBuf(CHUNK_SIZE), outBuf(CHUNK_SIZE) {
		if (LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION))) {
			dctx = nullptr;
			failed = true;
			errorMsg = "failed to initialize LZ4 decompression context";
		}
		setg(outBuf.data(), outBuf.data(), outBuf.data());
	}
	~Lz4InputStreamBuf() override {
		if (dctx)
			LZ4F_freeDecompressionContext(dctx);
	}

	bool has_error() const {
		return failed;
	}
	const std::string& error() const {
		return errorMsg;
	}
	bool verify_end() {
		if (failed)
			return false;
		if (gptr() < egptr()) {
			failed = true;
			errorMsg = "unexpected trailing uncompressed data in LZ4 database";
			return false;
		}
		while (!frameComplete) {
			if (inPos == inLen) {
				src.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
				inLen = static_cast<size_t>(src.gcount());
				inPos = 0;
				if (inLen == 0) {
					failed = true;
					errorMsg = "incomplete or corrupted LZ4 database stream";
					return false;
				}
			}
			size_t consumed = inLen - inPos;
			size_t produced = outBuf.size();
			const size_t rc = LZ4F_decompress(dctx, outBuf.data(), &produced, inBuf.data() + inPos, &consumed, nullptr);
			if (LZ4F_isError(rc)) {
				failed = true;
				errorMsg = std::string("LZ4 decompression failed: ") + LZ4F_getErrorName(rc);
				return false;
			}
			inPos += consumed;
			frameComplete = (rc == 0);
			if (produced > 0) {
				failed = true;
				errorMsg = "unexpected trailing uncompressed data in LZ4 database";
				return false;
			}
			if (consumed == 0) {
				failed = true;
				errorMsg = "stalled LZ4 decompression stream";
				return false;
			}
		}
		if (inPos < inLen || src.peek() != std::istream::traits_type::eof()) {
			failed = true;
			errorMsg = "unexpected trailing bytes after LZ4 database frame";
			return false;
		}
		return !src.bad();
	}

  protected:
	int_type underflow() override {
		if (gptr() < egptr())
			return traits_type::to_int_type(*gptr());
		if (failed || !dctx)
			return traits_type::eof();

		while (true) {
			if (frameComplete)
				return traits_type::eof();
			if (inPos == inLen) {
				src.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
				inLen = static_cast<size_t>(src.gcount());
				inPos = 0;
				if (inLen == 0) {
					if (!frameComplete || src.bad()) {
						failed = true;
						errorMsg = "incomplete or corrupted LZ4 database stream";
					}
					return traits_type::eof();
				}
			}
			size_t consumed = inLen - inPos;
			size_t produced = outBuf.size();
			const size_t rc = LZ4F_decompress(dctx, outBuf.data(), &produced, inBuf.data() + inPos, &consumed, nullptr);
			if (LZ4F_isError(rc)) {
				failed = true;
				errorMsg = std::string("LZ4 decompression failed: ") + LZ4F_getErrorName(rc);
				return traits_type::eof();
			}
			inPos += consumed;
			frameComplete = (rc == 0);
			if (produced > 0) {
				setg(outBuf.data(), outBuf.data(), outBuf.data() + produced);
				return traits_type::to_int_type(outBuf[0]);
			}
			if (consumed == 0) {
				failed = true;
				errorMsg = "stalled LZ4 decompression stream";
				return traits_type::eof();
			}
		}
	}
};

/// Fixed-memory streaming LZ4 frame output streambuf.
class Lz4OutputStreamBuf final : public std::streambuf {
	static constexpr size_t CHUNK_SIZE = 65536;
	std::ostream& dst;
	LZ4F_cctx* cctx = nullptr;
	LZ4F_preferences_t prefs{};
	std::vector<char> inBuf;
	std::vector<char> outBuf;
	bool began = false;
	bool finished = false;
	bool failed = false;
	std::string errorMsg;

	bool flush_chunk() {
		const size_t pending = static_cast<size_t>(pptr() - pbase());
		if (pending == 0)
			return !failed;
		const size_t written = LZ4F_compressUpdate(cctx, outBuf.data(), outBuf.size(), inBuf.data(), pending, nullptr);
		setp(inBuf.data(), inBuf.data() + inBuf.size());
		if (LZ4F_isError(written)) {
			failed = true;
			errorMsg = std::string("LZ4 compression failed: ") + LZ4F_getErrorName(written);
			return false;
		}
		if (written > 0) {
			dst.write(outBuf.data(), static_cast<std::streamsize>(written));
			if (!dst.good()) {
				failed = true;
				errorMsg = "failed to write compressed database bytes";
				return false;
			}
		}
		return true;
	}

  public:
	explicit Lz4OutputStreamBuf(std::ostream& d) : dst(d), inBuf(CHUNK_SIZE) {
		prefs.frameInfo.blockSizeID = LZ4F_max256KB;
		prefs.frameInfo.blockMode = LZ4F_blockLinked;
		prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;
		const size_t outCap = std::max<size_t>(LZ4F_compressBound(CHUNK_SIZE, &prefs), LZ4F_HEADER_SIZE_MAX);
		outBuf.resize(outCap);
		setp(inBuf.data(), inBuf.data() + inBuf.size());
	}
	~Lz4OutputStreamBuf() override {
		if (cctx)
			LZ4F_freeCompressionContext(cctx);
	}

	bool begin() {
		if (LZ4F_isError(LZ4F_createCompressionContext(&cctx, LZ4F_VERSION))) {
			cctx = nullptr;
			failed = true;
			errorMsg = "failed to initialize LZ4 compression context";
			return false;
		}
		const size_t hdr = LZ4F_compressBegin(cctx, outBuf.data(), outBuf.size(), &prefs);
		if (LZ4F_isError(hdr)) {
			failed = true;
			errorMsg = std::string("LZ4 frame header failed: ") + LZ4F_getErrorName(hdr);
			return false;
		}
		dst.write(outBuf.data(), static_cast<std::streamsize>(hdr));
		if (!dst.good()) {
			failed = true;
			errorMsg = "failed to write LZ4 frame header";
			return false;
		}
		began = true;
		return true;
	}

	bool finish() {
		if (failed)
			return false;
		if (!began || finished)
			return true;
		if (!flush_chunk())
			return false;
		const size_t endBytes = LZ4F_compressEnd(cctx, outBuf.data(), outBuf.size(), nullptr);
		if (LZ4F_isError(endBytes)) {
			failed = true;
			errorMsg = std::string("LZ4 frame finalize failed: ") + LZ4F_getErrorName(endBytes);
			return false;
		}
		if (endBytes > 0) {
			dst.write(outBuf.data(), static_cast<std::streamsize>(endBytes));
			if (!dst.good()) {
				failed = true;
				errorMsg = "failed to write LZ4 frame footer";
				return false;
			}
		}
		finished = true;
		return true;
	}

	bool has_error() const {
		return failed;
	}
	const std::string& error() const {
		return errorMsg;
	}

  protected:
	int_type overflow(int_type ch) override {
		if (failed || !began)
			return traits_type::eof();
		if (!flush_chunk())
			return traits_type::eof();
		if (!traits_type::eq_int_type(ch, traits_type::eof())) {
			*pptr() = traits_type::to_char_type(ch);
			pbump(1);
		}
		return traits_type::not_eof(ch);
	}
	int sync() override {
		return (began && !failed && flush_chunk()) ? 0 : -1;
	}
};

std::filesystem::path make_backup_path(const std::filesystem::path& filePath, int index) {
	std::filesystem::path filename = filePath.stem();
	filename += "_bak" + std::to_string(index);
	filename += filePath.extension();
	std::filesystem::path backupPath = filePath;
	backupPath.replace_filename(filename);
	return backupPath;
}

bool create_exclusive_temp_path(const std::filesystem::path& targetPath, std::filesystem::path& outTmpPath,
								std::string& error) {
	static std::atomic<uint64_t> tmpSeq{0};
#ifdef _WIN32
	const uint64_t pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
	const uint64_t pid = static_cast<uint64_t>(::getpid());
#endif
	const uint64_t tick = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
	for (int attempt = 0; attempt < 64; ++attempt) {
		const uint64_t seq = tmpSeq.fetch_add(1, std::memory_order_relaxed);
		std::filesystem::path candidate = targetPath;
		candidate += "." + std::to_string(pid) + "." + std::to_string(tick) + "." + std::to_string(seq) + ".tmp";
#ifdef _WIN32
		HANDLE h =
			CreateFileW(candidate.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			CloseHandle(h);
			outTmpPath = std::move(candidate);
			return true;
		}
		const DWORD errCode = GetLastError();
		if (errCode == ERROR_FILE_EXISTS || errCode == ERROR_ALREADY_EXISTS)
			continue;
		error = "failed to create unique temporary YXDB file " + path_to_utf8(candidate) + " (Win32 error " +
				std::to_string(errCode) + ")";
		return false;
#else
		const int fd = ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
		if (fd >= 0) {
			::close(fd);
			outTmpPath = std::move(candidate);
			return true;
		}
		if (errno == EEXIST)
			continue;
		error = "failed to create unique temporary YXDB file " + path_to_utf8(candidate) + ": " + std::strerror(errno);
		return false;
#endif
	}
	error = "failed to allocate unique temporary YXDB file after 64 attempts";
	return false;
}

bool atomic_replace_file(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& error) {
#ifdef _WIN32
	if (!MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		error = "failed to atomically replace " + path_to_utf8(dst) + " (Win32 error " +
				std::to_string(GetLastError()) + ")";
		return false;
	}
	return true;
#else
	if (::rename(src.c_str(), dst.c_str()) != 0) {
		error = "failed to atomically replace " + path_to_utf8(dst) + ": " + std::strerror(errno);
		return false;
	}
	return true;
#endif
}

struct FileFingerprint {
	bool existed = false;
	uint64_t size = 0;
	uint64_t hashLo = 0;
	uint64_t hashHi = 0;
};

bool fingerprint_stream(std::istream& is, FileFingerprint& out, std::string& error) {
	is.clear();
	is.seekg(0, std::ios::beg);
	if (!is) {
		error = "failed to seek YXDB stream for fingerprinting";
		return false;
	}
	uint64_t h1 = 14695981039346656037ULL;
	uint64_t h2 = 0x9e3779b97f4a7c15ULL;
	uint64_t total = 0;
	std::array<char, 16384> buf{};
	while (is) {
		is.read(buf.data(), static_cast<std::streamsize>(buf.size()));
		const std::streamsize got = is.gcount();
		for (std::streamsize i = 0; i < got; ++i) {
			const uint8_t b = static_cast<uint8_t>(buf[static_cast<size_t>(i)]);
			h1 ^= b;
			h1 *= 1099511628211ULL;
			h2 ^= static_cast<uint64_t>(b) ^ ((total + static_cast<uint64_t>(i)) & 0xffULL);
			h2 *= 0x100000001b3ULL;
			h2 ^= (h2 >> 31);
		}
		total += static_cast<uint64_t>(got);
	}
	if (is.bad()) {
		error = "I/O error while fingerprinting YXDB stream";
		return false;
	}
	is.clear();
	is.seekg(0, std::ios::beg);
	if (!is) {
		error = "failed to rewind YXDB stream after fingerprinting";
		return false;
	}
	out = {true, total, h1, h2};
	return true;
}

bool fingerprint_file(const std::filesystem::path& path, FileFingerprint& out, std::string& error) {
	std::error_code ec;
	const bool exists = std::filesystem::exists(path, ec);
	if (ec) {
		error = "failed to inspect YXDB file " + path_to_utf8(path) + ": " + ec.message();
		return false;
	}
	if (!exists) {
		out = {false, 0, 0, 0};
		return true;
	}
	std::ifstream file(path, std::ios::binary);
	if (!file.is_open() || !file) {
		error = "failed to open YXDB file for fingerprinting: " + path_to_utf8(path);
		return false;
	}
	return fingerprint_stream(file, out, error);
}

std::mutex& flush_commit_mutex() {
	static std::mutex m;
	return m;
}

// Short-lived cross-process commit lock around the baseline check, backup rotation,
// and atomic rename in flush(). Automatically cleans up the sibling `.lock` file on exit.
class ScopedFlushLock {
	std::unique_lock<std::mutex> inProcLock_;
	std::filesystem::path lockPath_;
	bool locked_ = false;
#ifdef _WIN32
	HANDLE handle_ = INVALID_HANDLE_VALUE;
#elif !defined(__EMSCRIPTEN__)
	int fd_ = -1;
#endif

  public:
	ScopedFlushLock(const std::filesystem::path& targetPath, std::string& error)
		: inProcLock_(flush_commit_mutex()), lockPath_(targetPath) {
		lockPath_ += ".lock";
#ifdef _WIN32
		for (int attempt = 0; attempt < 200; ++attempt) {
			HANDLE h = CreateFileW(lockPath_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
								   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
			if (h != INVALID_HANDLE_VALUE) {
				handle_ = h;
				locked_ = true;
				return;
			}
			const DWORD errCode = GetLastError();
			if (errCode == ERROR_SHARING_VIOLATION || errCode == ERROR_ACCESS_DENIED) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				continue;
			}
			error = "failed to acquire YXDB flush lock " + path_to_utf8(lockPath_) + " (Win32 error " +
					std::to_string(errCode) + ")";
			return;
		}
		error = "timed out acquiring YXDB flush lock: " + path_to_utf8(lockPath_);
#elif !defined(__EMSCRIPTEN__)
		for (int attempt = 0; attempt < 64; ++attempt) {
			const int fd = ::open(lockPath_.c_str(), O_CREAT | O_RDWR, 0644);
			if (fd < 0) {
				error = "failed to open YXDB flush lock " + path_to_utf8(lockPath_) + ": " + std::strerror(errno);
				return;
			}
			while (::flock(fd, LOCK_EX) != 0) {
				if (errno == EINTR)
					continue;
				error = "failed to lock YXDB flush lock " + path_to_utf8(lockPath_) + ": " + std::strerror(errno);
				::close(fd);
				return;
			}
			struct stat fdStat{};
			struct stat pathStat{};
			if (::fstat(fd, &fdStat) == 0 && ::stat(lockPath_.c_str(), &pathStat) == 0 &&
				fdStat.st_dev == pathStat.st_dev && fdStat.st_ino == pathStat.st_ino) {
				fd_ = fd;
				locked_ = true;
				return;
			}
			::close(fd);
		}
		error = "failed to stabilize YXDB flush lock: " + path_to_utf8(lockPath_);
#else
		locked_ = true;
#endif
	}

	ScopedFlushLock(const ScopedFlushLock&) = delete;
	ScopedFlushLock& operator=(const ScopedFlushLock&) = delete;

	~ScopedFlushLock() {
#ifdef _WIN32
		if (handle_ != INVALID_HANDLE_VALUE) {
			CloseHandle(handle_);
			handle_ = INVALID_HANDLE_VALUE;
		}
#elif !defined(__EMSCRIPTEN__)
		if (fd_ >= 0) {
			// Unlink while still holding flock(LOCK_EX) after all file mutations have completed.
			::unlink(lockPath_.c_str());
			::close(fd_);
			fd_ = -1;
		}
#endif
	}

	bool acquired() const {
		return locked_;
	}
};

} // namespace

std::filesystem::path path_from_utf8(std::string_view utf8) {
#ifdef _WIN32
	return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
#else
	return std::filesystem::path(utf8);
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
	const auto u8 = path.u8string();
	return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
	return path.string();
#endif
}

DBValue value_to_db(Value v, int ply) {
	if (!is_valid(v))
		return 0;
	if (is_win(v)) {
		// Momoku encodes an immediate 5-in-a-row win as mate_in(ply) (step 0), whereas
		// YXDB / Rapfi encodes it as DB_VALUE_MATE - 1 (+29999, step 1).
		const int dbStep = std::clamp(VALUE_MATE - v - ply + 1, 1, 499);
		return static_cast<DBValue>(DB_VALUE_MATE - dbStep);
	}
	if (is_loss(v)) {
		// Momoku encodes already-five on board as mated_in(ply - 1) (step -1 -> DB -30000)
		// and unavoidable loss in 2 plies as mated_in(ply + 1) (step 1 -> DB -29998).
		const int dbStep = std::clamp(VALUE_MATE + v - ply + 1, 0, 499);
		return static_cast<DBValue>(-DB_VALUE_MATE + dbStep);
	}
	return static_cast<DBValue>(std::clamp(v, -29000, 29000));
}

Value value_from_db(DBValue dbv, int ply) {
	const int v = int(dbv);
	if (v >= DB_VALUE_MATE_IN_MAX_PLY) {
		const int dbStep = std::clamp(DB_VALUE_MATE - v, 0, MAX_PLY);
		return mate_in(std::clamp(ply + dbStep - 1, 0, MAX_PLY - 1));
	}
	if (v <= -DB_VALUE_MATE_IN_MAX_PLY) {
		const int dbStep = std::clamp(DB_VALUE_MATE + v, 0, MAX_PLY);
		return mated_in(std::clamp(ply + dbStep - 1, 0, MAX_PLY - 1));
	}
	return Value(v);
}

bool check_overwrite(const DBRecord& oldRecord, const DBRecord& newRecord, OverwriteRule rule, int exactBias,
					 int depthBoundBias) {
	if (oldRecord.is_null())
		return true;

	const int labelDiff = label_compare(newRecord.label, oldRecord.label);
	switch (rule) {
	default:
	case OverwriteRule::Disabled:
		return false;
	case OverwriteRule::Always:
		return true;
	case OverwriteRule::BetterLabel:
		return !is_manual_control_label(oldRecord.label) && labelDiff > 0;
	case OverwriteRule::BetterValue:
		return !is_manual_control_label(oldRecord.label) &&
			   (labelDiff > 0 || (labelDiff == 0 && is_determined_label(oldRecord.label) &&
								  mate_rank(newRecord) > mate_rank(oldRecord)));
	case OverwriteRule::BetterDepthBound:
		return !is_manual_control_label(oldRecord.label) &&
			   (labelDiff > 0 || (labelDiff == 0 && !is_determined_label(oldRecord.label) &&
								  depth_bound_rank(newRecord, exactBias, depthBoundBias) >=
									  depth_bound_rank(oldRecord, exactBias, depthBoundBias) + depthBoundBias));
	case OverwriteRule::BetterValueDepthBound:
		return !is_manual_control_label(oldRecord.label) &&
			   (labelDiff > 0 || (labelDiff == 0 &&
								  (is_determined_label(oldRecord.label)
									   ? mate_rank(newRecord) > mate_rank(oldRecord)
									   : depth_bound_rank(newRecord, exactBias, depthBoundBias) >=
											 depth_bound_rank(oldRecord, exactBias, depthBoundBias) + depthBoundBias)));
	}
}

bool DBKey::operator<(const DBKey& rhs) const {
	if (rule != rhs.rule)
		return static_cast<uint8_t>(rule) < static_cast<uint8_t>(rhs.rule);
	if (boardWidth != rhs.boardWidth)
		return boardWidth < rhs.boardWidth;
	if (boardHeight != rhs.boardHeight)
		return boardHeight < rhs.boardHeight;

	const size_t lhsStones = num_stones();
	const size_t rhsStones = rhs.num_stones();
	if (lhsStones != rhsStones)
		return lhsStones < rhsStones;
	if (numBlackStones != rhs.numBlackStones)
		return numBlackStones < rhs.numBlackStones;

	if (stones.size() != rhs.stones.size())
		return stones.size() < rhs.stones.size();
	if (!stones.empty()) {
		const int cmp = std::memcmp(stones.data(), rhs.stones.data(), stones.size() * sizeof(StonePos));
		if (cmp != 0)
			return cmp < 0;
	}
	return static_cast<uint8_t>(sideToMove) < static_cast<uint8_t>(rhs.sideToMove);
}

bool DBKey::operator==(const DBKey& rhs) const {
	return rule == rhs.rule && boardWidth == rhs.boardWidth && boardHeight == rhs.boardHeight &&
		   sideToMove == rhs.sideToMove && numBlackStones == rhs.numBlackStones &&
		   numWhiteStones == rhs.numWhiteStones && stones == rhs.stones;
}

void to_smallest_key(DBKey& key) {
	const size_t total = key.num_stones();
	if (total == 0 || key.stones.size() != total || key.boardWidth <= 0 || key.boardHeight <= 0)
		return;

	std::sort(key.stones.begin(), key.stones.begin() + key.numBlackStones);
	std::sort(key.stones.begin() + key.numBlackStones, key.stones.end());

	const int maxTrans = (key.boardWidth == key.boardHeight) ? 8 : 4;
	DBKey best = key;
	DBKey candidate;
	candidate.rule = key.rule;
	candidate.boardWidth = key.boardWidth;
	candidate.boardHeight = key.boardHeight;
	candidate.sideToMove = key.sideToMove;
	candidate.numBlackStones = key.numBlackStones;
	candidate.numWhiteStones = key.numWhiteStones;
	candidate.stones.resize(total);

	for (int trans = 1; trans < maxTrans; ++trans) {
		for (size_t i = 0; i < total; ++i)
			candidate.stones[i] = apply_transform(key.stones[i], key.boardWidth, key.boardHeight, trans);
		std::sort(candidate.stones.begin(), candidate.stones.begin() + candidate.numBlackStones);
		std::sort(candidate.stones.begin() + candidate.numBlackStones, candidate.stones.end());
		if (candidate < best)
			best.stones.swap(candidate.stones);
	}
	key.stones.swap(best.stones);
}

DBKey construct_raw_key(const Position& pos) {
	return construct_raw_key(pos, from_rule(pos.rule()));
}

DBKey construct_raw_key(const Position& pos, Rule rule) {
	DBKey key;
	key.rule = rule;
	key.boardWidth = static_cast<int8_t>(pos.gameSize());
	key.boardHeight = static_cast<int8_t>(pos.gameSize());
	key.sideToMove = pos.side_to_move();

	const int n = pos.cntMove();
	key.stones.reserve(static_cast<size_t>(n));
	for (int i = 0; i < n; i += 2) {
		const Square sq = pos.moveAt(i);
		key.stones.push_back({static_cast<int8_t>(sq.x()), static_cast<int8_t>(sq.y())});
	}
	key.numBlackStones = static_cast<uint16_t>(key.stones.size());
	for (int i = 1; i < n; i += 2) {
		const Square sq = pos.moveAt(i);
		key.stones.push_back({static_cast<int8_t>(sq.x()), static_cast<int8_t>(sq.y())});
	}
	key.numWhiteStones = static_cast<uint16_t>(key.stones.size() - key.numBlackStones);
	return key;
}

DBKey construct_key(const Position& pos) {
	return construct_key(pos, from_rule(pos.rule()));
}

DBKey construct_key(const Position& pos, Rule rule) {
	DBKey key = construct_raw_key(pos, rule);
	to_smallest_key(key);
	return key;
}

DBKey construct_child_key(const DBKey& rawParent, Square sq) {
	if (rawParent.stones.size() != rawParent.num_stones())
		return DBKey{};
	DBKey child;
	child.rule = rawParent.rule;
	child.boardWidth = rawParent.boardWidth;
	child.boardHeight = rawParent.boardHeight;
	child.sideToMove = ~rawParent.sideToMove;
	child.numBlackStones = rawParent.numBlackStones + (rawParent.sideToMove == P1 ? 1 : 0);
	child.numWhiteStones = rawParent.numWhiteStones + (rawParent.sideToMove == P2 ? 1 : 0);
	child.stones.reserve(rawParent.num_stones() + 1);

	const StonePos added{static_cast<int8_t>(sq.x()), static_cast<int8_t>(sq.y())};
	child.stones.insert(child.stones.end(), rawParent.stones.begin(),
						rawParent.stones.begin() + rawParent.numBlackStones);
	if (rawParent.sideToMove == P1)
		child.stones.push_back(added);
	child.stones.insert(child.stones.end(), rawParent.stones.begin() + rawParent.numBlackStones,
						rawParent.stones.end());
	if (rawParent.sideToMove == P2)
		child.stones.push_back(added);

	to_smallest_key(child);
	return child;
}

void YXDBStorage::update_max_stones(Rule rule, uint16_t keyStones) {
	if (keyStones > maxStones.load(std::memory_order_relaxed))
		maxStones.store(keyStones, std::memory_order_relaxed);
	const size_t ruleIdx = static_cast<size_t>(rule);
	if (ruleIdx < maxStonesByRule.size() && keyStones > maxStonesByRule[ruleIdx].load(std::memory_order_relaxed))
		maxStonesByRule[ruleIdx].store(keyStones, std::memory_order_relaxed);
}

bool YXDBStorage::open(const std::filesystem::path& path, bool compress, int backups, bool ignoreCorrupted,
					   std::string& error) {
	UniqueLock lock(mutex);
	filePath = path;
	compressedSave = compress;
	numBackups = std::max(0, backups);
	recordsMap.clear();
	dirty = false;
	diskBaseline = {};
	maxStones.store(0, std::memory_order_relaxed);
	for (auto& slot : maxStonesByRule)
		slot.store(0, std::memory_order_relaxed);
	version.fetch_add(1, std::memory_order_release);
	error.clear();

	std::error_code existsEc;
	const bool fileExists = std::filesystem::exists(filePath, existsEc);
	if (existsEc) {
		error = "failed to inspect YXDB file " + path_to_utf8(filePath) + ": " + existsEc.message();
		return false;
	}
	if (!fileExists)
		return true;

	std::ifstream file(filePath, std::ios::binary);
	if (!file.is_open() || !file) {
		error = "failed to open YXDB file: " + path_to_utf8(filePath);
		return false;
	}

	FileFingerprint loadedFp{};
	if (!fingerprint_stream(file, loadedFp, error))
		return false;
	const DiskBaseline loadedBaseline{loadedFp.existed, loadedFp.size, loadedFp.hashLo, loadedFp.hashHi};

	uint32_t magic = 0;
	file.read(reinterpret_cast<char*>(&magic), sizeof(magic));
	const bool hasMagic = file.gcount() == static_cast<std::streamsize>(sizeof(magic));
	file.clear();
	file.seekg(0);

	if (hasMagic && magic == LZ4_FRAME_MAGIC) {
		Lz4InputStreamBuf lz4Buf(file);
		if (lz4Buf.has_error()) {
			error = lz4Buf.error();
			return false;
		}
		std::istream lz4Stream(&lz4Buf);
		const bool ok = load_stream(lz4Stream, ignoreCorrupted, error);
		if (!ok) {
			if (lz4Buf.has_error())
				error = lz4Buf.error();
			return false;
		}
		if (!lz4Buf.verify_end()) {
			if (!ignoreCorrupted) {
				error = lz4Buf.error();
				return false;
			}
		}
		diskBaseline = loadedBaseline;
		return true;
	}
	if (!load_stream(file, ignoreCorrupted, error))
		return false;
	diskBaseline = loadedBaseline;
	return true;
}

bool YXDBStorage::load_stream(std::istream& is, bool ignoreCorrupted, std::string& error) {
	uint32_t numRecords = 0;
	is.read(reinterpret_cast<char*>(&numRecords), sizeof(numRecords));
	if (!is) {
		error = "truncated YXDB header";
		return false;
	}

	std::vector<int8_t> buf(1024);
	auto readInt16At = [&buf](size_t offset) -> int16_t {
		int16_t v = 0;
		std::memcpy(&v, &buf[offset], sizeof(v));
		return v;
	};

	bool isUTF8 = false;
	auto hint = recordsMap.begin();

	for (uint32_t idx = 0; idx < numRecords; ++idx) {
		uint16_t numKeyBytes = 0;
		is.read(reinterpret_cast<char*>(&numKeyBytes), sizeof(numKeyBytes));
		if (!is) {
			if (ignoreCorrupted)
				break;
			error = "truncated YXDB key length at record " + std::to_string(idx);
			return false;
		}
		if (numKeyBytes == 0)
			continue;
		if (numKeyBytes < 3 || ((numKeyBytes - 3) % 2) != 0) {
			if (ignoreCorrupted)
				break;
			error = "invalid YXDB key byte length at record " + std::to_string(idx);
			return false;
		}
		if (numKeyBytes > buf.size())
			buf.resize(numKeyBytes);
		is.read(reinterpret_cast<char*>(buf.data()), numKeyBytes);
		if (!is) {
			if (ignoreCorrupted)
				break;
			error = "truncated YXDB key payload at record " + std::to_string(idx);
			return false;
		}

		const uint8_t rawRule = static_cast<uint8_t>(buf[0]);
		const int boardXLen = static_cast<int>(buf[1]);
		const int boardYLen = static_cast<int>(buf[2]);

		const uint16_t numStones = static_cast<uint16_t>((numKeyBytes - 3) / 2);
		const uint16_t numBlackSlots = static_cast<uint16_t>((numStones + 1) / 2);
		const uint16_t numWhiteSlots = static_cast<uint16_t>(numStones / 2);
		const Piece sideToMove = (numBlackSlots == numWhiteSlots) ? P1 : P2;

		uint16_t numRecordBytes = 0;
		auto readRecordPayload = [&]() -> bool {
			is.read(reinterpret_cast<char*>(&numRecordBytes), sizeof(numRecordBytes));
			if (!is)
				return false;
			if (numRecordBytes > buf.size())
				buf.resize(numRecordBytes);
			if (numRecordBytes > 0)
				is.read(reinterpret_cast<char*>(buf.data()), numRecordBytes);
			return bool(is);
		};

		// Metadata record has board size 0x0 and no stones.
		if (boardXLen == 0 && boardYLen == 0 && numStones == 0) {
			if (!readRecordPayload()) {
				if (ignoreCorrupted)
					break;
				error = "truncated YXDB metadata payload at record " + std::to_string(idx);
				return false;
			}
			if (numRecordBytes >= 5 + UTF8_METADATA.size()) {
				const std::string_view meta(reinterpret_cast<const char*>(&buf[5]), numRecordBytes - 5);
				if (meta.rfind(UTF8_METADATA, 0) == 0)
					isUTF8 = true;
			}
			continue;
		}

		if (rawRule >= static_cast<uint8_t>(Rule::RULE_NB) || boardXLen <= 0 || boardYLen <= 0 ||
			boardXLen > DB_MAX_BOARD_SIZE || boardYLen > DB_MAX_BOARD_SIZE ||
			numStones > static_cast<uint16_t>(2 * boardXLen * boardYLen + 1)) {
			if (!readRecordPayload()) {
				if (ignoreCorrupted)
					break;
				error = "truncated YXDB record payload at record " + std::to_string(idx);
				return false;
			}
			if (ignoreCorrupted)
				continue;
			error = "invalid YXDB key header at record " + std::to_string(idx);
			return false;
		}

		DBKey key;
		key.rule = static_cast<Rule>(rawRule);
		key.boardWidth = static_cast<int8_t>(boardXLen);
		key.boardHeight = static_cast<int8_t>(boardYLen);
		key.sideToMove = sideToMove;
		key.stones.reserve(numStones);

		bool keyValid = true;
		bool seenBlackPass = false;
		for (uint16_t b = 0; b < numBlackSlots; ++b) {
			const int8_t x = buf[3 + b * 2];
			const int8_t y = buf[4 + b * 2];
			if (x == -1 && y == -1) {
				seenBlackPass = true;
				continue;
			}
			if (!seenBlackPass && x >= 0 && y >= 0 && x < boardXLen && y < boardYLen) {
				key.stones.push_back({x, y});
			} else {
				keyValid = false;
				break;
			}
		}
		key.numBlackStones = static_cast<uint16_t>(key.stones.size());

		if (keyValid) {
			bool seenWhitePass = false;
			for (uint16_t w = 0; w < numWhiteSlots; ++w) {
				const int8_t x = buf[3 + (numBlackSlots + w) * 2];
				const int8_t y = buf[4 + (numBlackSlots + w) * 2];
				if (x == -1 && y == -1) {
					seenWhitePass = true;
					continue;
				}
				if (!seenWhitePass && x >= 0 && y >= 0 && x < boardXLen && y < boardYLen) {
					key.stones.push_back({x, y});
				} else {
					keyValid = false;
					break;
				}
			}
			key.numWhiteStones = static_cast<uint16_t>(key.stones.size() - key.numBlackStones);
		}

		if (!readRecordPayload()) {
			if (ignoreCorrupted)
				break;
			error = "truncated YXDB record payload at record " + std::to_string(idx);
			return false;
		}
		if (!keyValid || !is_valid_key(key)) {
			if (ignoreCorrupted)
				continue;
			error = "invalid stone coordinate in YXDB record " + std::to_string(idx);
			return false;
		}
		to_smallest_key(key);

		DBRecord record;
		record.label = numRecordBytes > 0 ? static_cast<DBLabel>(buf[0]) : LABEL_NULL;
		record.value = numRecordBytes > 2 ? DBValue(readInt16At(1)) : DBValue(0);
		record.depthbound = numRecordBytes > 4 ? DBDepthBound(readInt16At(3)) : DBDepthBound(0);
		if (numRecordBytes > 5) {
			const std::string_view rawText(reinterpret_cast<const char*>(&buf[5]),
										   static_cast<size_t>(numRecordBytes - 5));
			record.text = isUTF8 ? std::string(rawText) : legacy_cp_to_utf8(rawText);
		}
		record = normalized_record(std::move(record));

		const Rule keyRule = key.rule;
		const uint16_t keyStones = static_cast<uint16_t>(key.num_stones());
		const size_t beforeSize = recordsMap.size();
		hint = recordsMap.emplace_hint(hint, std::move(key), std::move(record));
		if (recordsMap.size() == beforeSize) {
			if (!ignoreCorrupted) {
				error = "duplicate canonical key in YXDB record " + std::to_string(idx);
				return false;
			}
			continue;
		}
		update_max_stones(keyRule, keyStones);
	}

	if (!ignoreCorrupted && is.peek() != std::istream::traits_type::eof()) {
		error = "unexpected trailing data after declared YXDB records";
		return false;
	}

	if (!isUTF8 && !recordsMap.empty())
		dirty = true;
	return true;
}

bool YXDBStorage::save_stream(std::ostream& os, std::string& error) const {
	const uint32_t numRecords = static_cast<uint32_t>(recordsMap.size() + 1);
	os.write(reinterpret_cast<const char*>(&numRecords), sizeof(numRecords));

	// Write UTF-8 metadata sentinel record (board size 0x0).
	{
		const uint16_t numMetaKeyBytes = 3;
		const char metaKeyData[3] = {0, 0, 0};
		os.write(reinterpret_cast<const char*>(&numMetaKeyBytes), sizeof(numMetaKeyBytes));
		os.write(metaKeyData, 3);

		const uint16_t numRecordBytes = static_cast<uint16_t>(5 + UTF8_METADATA.size());
		const char metaRecordData[5] = {0, 0, 0, 0, 0};
		os.write(reinterpret_cast<const char*>(&numRecordBytes), sizeof(numRecordBytes));
		os.write(metaRecordData, 5);
		os.write(UTF8_METADATA.data(), static_cast<std::streamsize>(UTF8_METADATA.size()));
	}

	const int8_t passMove[2] = {-1, -1};
	for (const auto& [key, record] : recordsMap) {
		if (!is_valid_key(key)) {
			error = "cannot serialize malformed YXDB key";
			return false;
		}
		// Compute minimum (numBlackSlots, numWhiteSlots) whose parity encodes key.sideToMove
		// and holds both stone counts without swapping colors when either side passed:
		//   STM == P1 => numBlackSlots == numWhiteSlots == S
		//   STM == P2 => numBlackSlots == S + 1, numWhiteSlots == S
		size_t numBlackSlots = 0;
		size_t numWhiteSlots = 0;
		if (key.sideToMove == P1) {
			const size_t s = std::max<size_t>(key.numBlackStones, key.numWhiteStones);
			numBlackSlots = s;
			numWhiteSlots = s;
		} else {
			const size_t s =
				std::max<size_t>(key.numWhiteStones, key.numBlackStones > 0 ? size_t(key.numBlackStones) - 1 : 0);
			numBlackSlots = s + 1;
			numWhiteSlots = s;
		}
		const size_t totalSlots = numBlackSlots + numWhiteSlots;
		const size_t keyByteCount = 3 + 2 * totalSlots;
		if (keyByteCount > std::numeric_limits<uint16_t>::max()) {
			error = "YXDB key exceeds maximum serializable length";
			return false;
		}
		const uint16_t numKeyBytes = static_cast<uint16_t>(keyByteCount);

		os.write(reinterpret_cast<const char*>(&numKeyBytes), sizeof(numKeyBytes));
		const int8_t header[3] = {static_cast<int8_t>(key.rule), key.boardWidth, key.boardHeight};
		os.write(reinterpret_cast<const char*>(header), 3);

		if (key.numBlackStones > 0) {
			os.write(reinterpret_cast<const char*>(key.stones.data()),
					 static_cast<std::streamsize>(key.numBlackStones * sizeof(StonePos)));
		}
		for (size_t p = key.numBlackStones; p < numBlackSlots; ++p)
			os.write(reinterpret_cast<const char*>(passMove), 2);
		if (key.numWhiteStones > 0) {
			os.write(reinterpret_cast<const char*>(key.stones.data() + key.numBlackStones),
					 static_cast<std::streamsize>(key.numWhiteStones * sizeof(StonePos)));
		}
		for (size_t p = key.numWhiteStones; p < numWhiteSlots; ++p)
			os.write(reinterpret_cast<const char*>(passMove), 2);

		if (record.is_null() && record.text.empty()) {
			const uint16_t zero = 0;
			os.write(reinterpret_cast<const char*>(&zero), sizeof(zero));
		} else {
			if (record.text.size() > DB_MAX_TEXT_BYTES) {
				error = "YXDB comment exceeds maximum " + std::to_string(DB_MAX_TEXT_BYTES) + " bytes";
				return false;
			}
			const DBLabel outLabel = record.is_null() ? LABEL_NONE : record.label;
			const uint16_t numRecordBytes = static_cast<uint16_t>(5 + record.text.size());
			os.write(reinterpret_cast<const char*>(&numRecordBytes), sizeof(numRecordBytes));
			os.write(reinterpret_cast<const char*>(&outLabel), sizeof(DBLabel));
			os.write(reinterpret_cast<const char*>(&record.value), sizeof(DBValue));
			os.write(reinterpret_cast<const char*>(&record.depthbound), sizeof(DBDepthBound));
			if (!record.text.empty())
				os.write(record.text.data(), static_cast<std::streamsize>(record.text.size()));
		}
		if (!os.good()) {
			error = "stream write failure while serializing YXDB";
			return false;
		}
	}
	return os.good();
}

bool YXDBStorage::flush(std::string& error) {
	UniqueLock lock(mutex);
	error.clear();

	if (filePath.empty()) {
		error = "no database file path configured";
		return false;
	}
	std::error_code existsEc;
	const bool fileExists = std::filesystem::exists(filePath, existsEc);
	if (existsEc) {
		error = "failed to inspect YXDB file " + path_to_utf8(filePath) + ": " + existsEc.message();
		return false;
	}
	if (!dirty && fileExists)
		return true;

	if (filePath.has_parent_path()) {
		std::error_code ec;
		std::filesystem::create_directories(filePath.parent_path(), ec);
	}

	// Stage the full serialized database into an exclusively created unique sibling
	// temporary file, then serialize the commit step behind a cross-process lock and
	// baseline content-fingerprint check so independent writers can never silently
	// overwrite each other's saved records.
	std::filesystem::path tmpPath;
	if (!create_exclusive_temp_path(filePath, tmpPath, error))
		return false;
	auto cleanupTmp = [&]() {
		std::error_code ec;
		std::filesystem::remove(tmpPath, ec);
	};
	{
		std::ofstream outFile(tmpPath, std::ios::binary | std::ios::trunc);
		if (!outFile.is_open() || !outFile) {
			error = "failed to open temporary YXDB file for writing: " + path_to_utf8(tmpPath);
			cleanupTmp();
			return false;
		}
		if (compressedSave) {
			Lz4OutputStreamBuf lz4Buf(outFile);
			if (!lz4Buf.begin()) {
				error = lz4Buf.error();
				outFile.close();
				cleanupTmp();
				return false;
			}
			std::ostream lz4Stream(&lz4Buf);
			if (!save_stream(lz4Stream, error) || !lz4Buf.finish()) {
				if (error.empty() || lz4Buf.has_error())
					error = lz4Buf.has_error() ? lz4Buf.error() : error;
				outFile.close();
				cleanupTmp();
				return false;
			}
		} else {
			if (!save_stream(outFile, error)) {
				outFile.close();
				cleanupTmp();
				return false;
			}
		}
		outFile.flush();
		outFile.close();
		if (!outFile) {
			error = "failed to flush and close temporary YXDB file: " + path_to_utf8(tmpPath);
			cleanupTmp();
			return false;
		}
	}

	FileFingerprint newFp{};
	if (!fingerprint_file(tmpPath, newFp, error)) {
		cleanupTmp();
		return false;
	}
	const DiskBaseline newBaseline{newFp.existed, newFp.size, newFp.hashLo, newFp.hashHi};

	ScopedFlushLock commitLock(filePath, error);
	if (!commitLock.acquired()) {
		cleanupTmp();
		return false;
	}

	FileFingerprint currentFp{};
	if (!fingerprint_file(filePath, currentFp, error)) {
		cleanupTmp();
		return false;
	}
	const DiskBaseline currentBaseline{currentFp.existed, currentFp.size, currentFp.hashLo, currentFp.hashHi};
	if (currentBaseline != diskBaseline) {
		error = "YXDB file changed on disk since it was loaded; refusing to overwrite: " + path_to_utf8(filePath);
		cleanupTmp();
		return false;
	}

	// Create rolling backups while keeping the live file intact on disk until atomic replacement.
	if (numBackups > 0 && currentBaseline.existed) {
		for (int i = numBackups; i > 1; --i) {
			const std::filesystem::path src = make_backup_path(filePath, i - 1);
			const std::filesystem::path dst = make_backup_path(filePath, i);
			std::error_code ec;
			const bool srcExists = std::filesystem::exists(src, ec);
			if (ec) {
				error = "failed to inspect YXDB backup " + path_to_utf8(src) + ": " + ec.message();
				cleanupTmp();
				return false;
			}
			if (srcExists) {
				if (!atomic_replace_file(src, dst, error)) {
					cleanupTmp();
					return false;
				}
			}
		}
		const std::filesystem::path bak1 = make_backup_path(filePath, 1);
		std::error_code ec;
		std::filesystem::copy_file(filePath, bak1, std::filesystem::copy_options::overwrite_existing, ec);
		if (ec) {
			error = "failed to create YXDB backup " + path_to_utf8(bak1) + ": " + ec.message();
			cleanupTmp();
			return false;
		}
	}

	if (!atomic_replace_file(tmpPath, filePath, error)) {
		cleanupTmp();
		return false;
	}

	diskBaseline = newBaseline;
	dirty = false;
	return true;
}

std::map<DBKey, DBRecord>::const_iterator YXDBStorage::find_canonical_locked(const DBKey& key) const {
	auto it = recordsMap.find(key);
	if (it == recordsMap.end() && is_valid_key(key)) {
		DBKey canonical = key;
		to_smallest_key(canonical);
		if (!(canonical == key))
			it = recordsMap.find(canonical);
	}
	return it;
}

bool YXDBStorage::get(const DBKey& key, DBRecord& record, DBRecordMask mask) const {
	SharedLock lock(mutex);
	const auto it = find_canonical_locked(key);
	if (it == recordsMap.end())
		return false;
	record.update(it->second, mask);
	return true;
}

bool YXDBStorage::get_canonical(const DBKey& canonicalKey, DBRecord& record, DBRecordMask mask) const {
	SharedLock lock(mutex);
	const auto it = recordsMap.find(canonicalKey);
	if (it == recordsMap.end())
		return false;
	record.update(it->second, mask);
	return true;
}

YXDBStorage::ParentQueryContext YXDBStorage::make_parent_context(const DBKey& rawParent) const {
	ParentQueryContext ctx;
	if (is_valid_key(rawParent)) {
		ctx.rawParent = rawParent;
		ctx.valid = true;
	}
	return ctx;
}

bool YXDBStorage::get_child(const ParentQueryContext& parent, Square sq, DBRecord& record, DBRecordMask mask) const {
	if (!parent.valid || !sq.is_ok())
		return false;
	const int x = sq.x();
	const int y = sq.y();
	if (x < 0 || x >= parent.rawParent.boardWidth || y < 0 || y >= parent.rawParent.boardHeight)
		return false;
	const DBKey childKey = construct_child_key(parent.rawParent, sq);
	return get_canonical(childKey, record, mask);
}

bool YXDBStorage::get_child(const DBKey& rawParent, Square sq, DBRecord& record, DBRecordMask mask) const {
	return get_child(make_parent_context(rawParent), sq, record, mask);
}

bool YXDBStorage::get_versioned(const DBKey& key, DBRecord& record, DBRecordMask mask, uint64_t& outVersion) const {
	SharedLock lock(mutex);
	outVersion = version.load(std::memory_order_relaxed);
	const auto it = find_canonical_locked(key);
	if (it == recordsMap.end())
		return false;
	record.update(it->second, mask);
	return true;
}

bool YXDBStorage::get_canonical_versioned(const DBKey& canonicalKey, DBRecord& record, DBRecordMask mask,
										  uint64_t& outVersion) const {
	SharedLock lock(mutex);
	outVersion = version.load(std::memory_order_relaxed);
	const auto it = recordsMap.find(canonicalKey);
	if (it == recordsMap.end())
		return false;
	record.update(it->second, mask);
	return true;
}

void YXDBStorage::set(const DBKey& key, const DBRecord& record, DBRecordMask mask) {
	if (!is_valid_key(key))
		return;
	DBKey canonical = key;
	to_smallest_key(canonical);
	UniqueLock lock(mutex);
	const uint16_t keyStones = static_cast<uint16_t>(canonical.num_stones());
	auto it = recordsMap.find(canonical);
	if (it != recordsMap.end()) {
		it->second.update(record, mask);
		it->second = normalized_record(std::move(it->second));
	} else {
		DBRecord masked{};
		masked.update(record, mask);
		recordsMap.emplace(std::move(canonical), normalized_record(std::move(masked)));
	}
	update_max_stones(key.rule, keyStones);
	dirty = true;
	version.fetch_add(1, std::memory_order_release);
}

bool YXDBStorage::save_with_rule(const DBKey& key, const DBRecord& record, OverwriteRule rule, DBRecordMask mask) {
	if (!is_valid_key(key))
		return false;
	DBKey canonical = key;
	to_smallest_key(canonical);
	UniqueLock lock(mutex);
	const uint16_t keyStones = static_cast<uint16_t>(canonical.num_stones());
	auto it = recordsMap.find(canonical);
	if (it != recordsMap.end()) {
		DBRecord candidate = it->second;
		candidate.update(record, mask);
		candidate = normalized_record(std::move(candidate));
		if (!check_overwrite(it->second, candidate, rule))
			return false;
		it->second = std::move(candidate);
	} else {
		DBRecord masked{};
		masked.update(record, mask);
		recordsMap.emplace(std::move(canonical), normalized_record(std::move(masked)));
	}
	update_max_stones(key.rule, keyStones);
	dirty = true;
	version.fetch_add(1, std::memory_order_release);
	return true;
}

bool YXDBStorage::del(const DBKey& key) {
	UniqueLock lock(mutex);
	auto it = recordsMap.find(key);
	if (it == recordsMap.end() && is_valid_key(key)) {
		DBKey canonical = key;
		to_smallest_key(canonical);
		if (!(canonical == key))
			it = recordsMap.find(canonical);
	}
	if (it == recordsMap.end())
		return false;
	const Rule keyRule = it->first.rule;
	const uint16_t keyStones = static_cast<uint16_t>(it->first.num_stones());
	recordsMap.erase(it);
	const size_t ruleIdx = static_cast<size_t>(keyRule);
	if (ruleIdx < maxStonesByRule.size() && keyStones >= maxStonesByRule[ruleIdx].load(std::memory_order_relaxed)) {
		uint16_t newRuleMax = 0;
		uint16_t newGlobalMax = 0;
		for (const auto& [k, _] : recordsMap) {
			const uint16_t s = static_cast<uint16_t>(k.num_stones());
			if (s > newGlobalMax)
				newGlobalMax = s;
			if (k.rule == keyRule && s > newRuleMax)
				newRuleMax = s;
		}
		maxStonesByRule[ruleIdx].store(newRuleMax, std::memory_order_relaxed);
		maxStones.store(newGlobalMax, std::memory_order_relaxed);
	}
	dirty = true;
	version.fetch_add(1, std::memory_order_release);
	return true;
}

size_t YXDBStorage::size() const {
	SharedLock lock(mutex);
	return recordsMap.size();
}

bool YXDBStorage::is_dirty() const {
	SharedLock lock(mutex);
	return dirty;
}

bool YXDBStorage::is_compressed() const {
	SharedLock lock(mutex);
	return compressedSave;
}

void YXDBStorage::set_compressed(bool compress) {
	UniqueLock lock(mutex);
	compressedSave = compress;
}

void YXDBStorage::set_backups(int backups) {
	UniqueLock lock(mutex);
	numBackups = std::max(0, backups);
}

std::filesystem::path YXDBStorage::path() const {
	SharedLock lock(mutex);
	return filePath;
}

bool DBClient::query_search(const Position& pos, DBSearchRecord& out) {
	return query_search(pos, out, from_rule(pos.rule()));
}

bool DBClient::query_search(const Position& pos, DBSearchRecord& out, Rule rule) {
	if (!storage || pos.cntMove() > static_cast<int>(storage->max_stones(rule)))
		return false;

	const uint64_t ver = storage->storage_version();
	const Key z = cache_key(pos, rule);
	CacheSlot& slot = cache[z & (CACHE_SIZE - 1)];
	if (ver == cachedVersion && slot.state != 0 && slot.zobrist == z) {
		if (slot.state == 2) {
			out.label = slot.label;
			out.value = slot.value;
			out.depthbound = slot.depthbound;
			return true;
		}
		return false;
	}

	const DBKey key = construct_key(pos, rule);
	DBRecord rec;
	uint64_t readVersion = 0;
	const bool found = storage->get_canonical_versioned(key, rec, RECORD_MASK_LVDB, readVersion);
	if (readVersion != cachedVersion) {
		clear_cache();
		cachedVersion = readVersion;
	}
	slot.zobrist = z;
	if (found) {
		slot.label = rec.label;
		slot.value = rec.value;
		slot.depthbound = rec.depthbound;
		slot.state = 2;
		out.label = rec.label;
		out.value = rec.value;
		out.depthbound = rec.depthbound;
	} else {
		slot.state = 1;
	}
	return found;
}

bool DBClient::query(const Position& pos, DBRecord& out) {
	return query(pos, out, from_rule(pos.rule()));
}

bool DBClient::query(const Position& pos, DBRecord& out, Rule rule) {
	DBSearchRecord sr;
	if (!query_search(pos, sr, rule))
		return false;
	out.label = sr.label;
	out.value = sr.value;
	out.depthbound = sr.depthbound;
	out.text.clear();
	return true;
}

std::vector<std::pair<Square, DBRecord>> DBClient::query_children(const Position& pos, DBRecordMask mask) const {
	return query_children(pos, from_rule(pos.rule()), mask);
}

std::vector<std::pair<Square, DBRecord>> DBClient::query_children(const Position& pos, Rule rule,
																  DBRecordMask mask) const {
	std::vector<std::pair<Square, DBRecord>> out;
	if (!storage || pos.cntMove() + 1 > static_cast<int>(storage->max_stones(rule)))
		return out;

	const auto parentCtx = storage->make_parent_context(construct_raw_key(pos, rule));
	if (!parentCtx.is_valid())
		return out;
	const int n = pos.gameSize();
	for (int x = 0; x < n; ++x) {
		for (int y = 0; y < n; ++y) {
			const Square sq(x, y);
			if (pos[sq] != Empty)
				continue;
			DBRecord rec;
			if (storage->get_child(parentCtx, sq, rec, mask))
				out.emplace_back(sq, std::move(rec));
		}
	}
	return out;
}

bool DBClient::save(const Position& pos, const DBRecord& record, OverwriteRule owRule, DBRecordMask mask) {
	return save(pos, record, owRule, from_rule(pos.rule()), mask);
}

bool DBClient::save(const Position& pos, const DBRecord& record, OverwriteRule owRule, Rule rule, DBRecordMask mask) {
	if (!storage)
		return false;
	// Leave cachedVersion unadvanced on successful write so the next query_search()
	// observes the incremented storage version, clears all D4-symmetric sibling slots,
	// and reloads the exact normalized/masked record linearly under SharedLock.
	const DBKey key = construct_key(pos, rule);
	return storage->save_with_rule(key, record, owRule, mask);
}

std::string format_label(DBLabel label) {
	const DBLabel norm = normalize_label(label);
	switch (norm) {
	case LABEL_NULL:
		return "null";
	case LABEL_NONE:
		return "none";
	case LABEL_FORCEMOVE:
		return "!";
	case LABEL_WIN:
		return "w";
	case LABEL_LOSE:
		return "l";
	case LABEL_DRAW:
		return "d";
	case LABEL_BLOCKMOVE:
		return "x";
	default: {
		std::ostringstream hexOut;
		hexOut << "0x" << std::hex << std::setw(2) << std::setfill('0') << int(static_cast<unsigned char>(label));
		return hexOut.str();
	}
	}
}

bool parse_label(std::string_view token, DBLabel& out) {
	if (token == "null" || token == "NULL") {
		out = LABEL_NULL;
		return true;
	}
	if (token == "none" || token == "NONE" || token == "-") {
		out = LABEL_NONE;
		return true;
	}
	if (token.size() == 1) {
		const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(token[0])));
		if (c == '!' || c == 'w' || c == 'l' || c == 'd' || c == 'x') {
			out = static_cast<DBLabel>(c);
			return true;
		}
	}
	return false;
}

std::string format_bound(Bound bound) {
	switch (bound) {
	case BOUND_EXACT:
		return "exact";
	case BOUND_LOWER:
		return "lower";
	case BOUND_UPPER:
		return "upper";
	default:
		return "none";
	}
}

bool parse_bound(std::string_view token, Bound& out) {
	if (token == "exact") {
		out = BOUND_EXACT;
		return true;
	}
	if (token == "lower") {
		out = BOUND_LOWER;
		return true;
	}
	if (token == "upper") {
		out = BOUND_UPPER;
		return true;
	}
	if (token == "none") {
		out = BOUND_NONE;
		return true;
	}
	return false;
}

std::vector<std::pair<DBKey, DBRecord>> YXDBStorage::snapshot() const {
	SharedLock lock(mutex);
	std::vector<std::pair<DBKey, DBRecord>> out;
	out.reserve(recordsMap.size());
	for (const auto& kv : recordsMap)
		out.emplace_back(kv.first, kv.second);
	return out;
}

size_t YXDBStorage::erase_keys(const std::vector<DBKey>& keys) {
	UniqueLock lock(mutex);
	size_t removed = 0;
	for (const DBKey& key : keys) {
		auto it = recordsMap.find(key);
		if (it == recordsMap.end() && is_valid_key(key)) {
			DBKey canonical = key;
			to_smallest_key(canonical);
			it = recordsMap.find(canonical);
		}
		if (it != recordsMap.end()) {
			recordsMap.erase(it);
			++removed;
		}
	}
	if (removed > 0) {
		uint16_t newGlobalMax = 0;
		std::array<uint16_t, static_cast<size_t>(Rule::RULE_NB)> newRuleMax{};
		for (const auto& kv : recordsMap) {
			const uint16_t s = static_cast<uint16_t>(kv.first.num_stones());
			if (s > newGlobalMax)
				newGlobalMax = s;
			const size_t ri = static_cast<size_t>(kv.first.rule);
			if (ri < newRuleMax.size() && s > newRuleMax[ri])
				newRuleMax[ri] = s;
		}
		for (size_t ri = 0; ri < maxStonesByRule.size(); ++ri)
			maxStonesByRule[ri].store(newRuleMax[ri], std::memory_order_relaxed);
		maxStones.store(newGlobalMax, std::memory_order_relaxed);
		dirty = true;
		version.fetch_add(1, std::memory_order_release);
	}
	return removed;
}

namespace {

constexpr char kBoardTextHeader[] = "@BTXT@";
constexpr size_t kBoardTextHeaderLen = 6; // strlen("@BTXT@")

char coord_to_hex_char(int coord) {
	return coord < 10 ? static_cast<char>('0' + coord) : static_cast<char>('A' + coord - 10);
}

int hex_char_to_coord(char hex) {
	if (hex >= '0' && hex <= '9')
		return hex - '0';
	if (hex >= 'A' && hex <= 'Z')
		return hex - 'A' + 10;
	if (hex >= 'a' && hex <= 'z')
		return hex - 'a' + 10;
	return -1;
}

bool has_board_text_segment(const std::string& rawText) {
	return rawText.size() >= kBoardTextHeaderLen &&
		   rawText.compare(0, kBoardTextHeaderLen, kBoardTextHeader) == 0;
}

size_t board_text_segment_end(const std::string& rawText) {
	const size_t sep = rawText.find('\b');
	return std::min(sep == std::string::npos ? rawText.size() : sep, rawText.size());
}

std::string raw_comment_tail(const std::string& rawText) {
	if (!has_board_text_segment(rawText))
		return rawText;
	const size_t sep = rawText.find('\b');
	if (sep == std::string::npos)
		return {};
	return rawText.substr(sep + 1);
}

std::string replace_all_str(std::string s, std::string_view from, std::string_view to) {
	if (from.empty())
		return s;
	size_t pos = 0;
	while ((pos = s.find(from, pos)) != std::string::npos) {
		s.replace(pos, from.size(), to);
		pos += to.size();
	}
	return s;
}

std::string trim_copy(std::string s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
		s.erase(s.begin());
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
		s.pop_back();
	return s;
}

bool is_key_symmetry_momoku(const DBKey& canonicalKey, int trans) {
	if (canonicalKey.boardWidth != canonicalKey.boardHeight && trans != 1 && trans != 2 && trans != 3)
		return false; // non-square keys only support non-axis-swapping transforms
	DBKey test = canonicalKey;
	const size_t nb = test.numBlackStones;
	for (auto& st : test.stones)
		st = apply_transform(st, test.boardWidth, test.boardHeight, trans);
	std::sort(test.stones.begin(), test.stones.begin() + nb);
	std::sort(test.stones.begin() + nb, test.stones.end());
	return test.stones == canonicalKey.stones;
}

StonePos transform_point(int x, int y, int w, int h, int trans) {
	return apply_transform(StonePos{static_cast<int8_t>(x), static_cast<int8_t>(y)}, w, h, trans);
}

bool canonical_point_less(StonePos a, StonePos b) {
	// Meter Pos packed order: row-major by (y, x).
	return a.y != b.y ? a.y < b.y : a.x < b.x;
}

std::string to_upper_ascii_str(std::string s) {
	for (char& c : s)
		c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	return s;
}

bool valid_utf8_bytes(const std::string& s) {
	size_t i = 0, n = s.size();
	while (i < n) {
		const unsigned char c = static_cast<unsigned char>(s[i]);
		if (c < 0x80) {
			++i;
			continue;
		}
		size_t extra = 0;
		uint32_t cp = 0;
		if ((c & 0xE0) == 0xC0) {
			extra = 1;
			cp = c & 0x1F;
		} else if ((c & 0xF0) == 0xE0) {
			extra = 2;
			cp = c & 0x0F;
		} else if ((c & 0xF8) == 0xF0) {
			extra = 3;
			cp = c & 0x07;
		} else {
			return false;
		}
		if (i + extra >= n)
			return false;
		for (size_t k = 1; k <= extra; ++k) {
			const unsigned char cc = static_cast<unsigned char>(s[i + k]);
			if ((cc & 0xC0) != 0x80)
				return false;
			cp = (cp << 6) | (cc & 0x3F);
		}
		if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
			cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
			return false;
		i += extra + 1;
	}
	return true;
}

std::string lib_text_to_utf8(const std::string& raw) {
	if (raw.empty() || valid_utf8_bytes(raw))
		return raw;
	return acp_to_utf8(raw);
}

::Rule engine_rule_of(Rule rule) {
	return static_cast<::Rule>(static_cast<uint8_t>(rule));
}

std::vector<std::pair<Square, DBRecord>> query_db_children(const YXDBStorage& src, const Position& pos, Rule rule) {
	std::vector<std::pair<Square, DBRecord>> children;
	const int n = pos.gameSize();
	if (pos.cntMove() + 1 > static_cast<int>(src.max_stones(rule)))
		return children;
	const auto parentCtx = src.make_parent_context(construct_raw_key(pos, rule));
	if (!parentCtx.is_valid())
		return children;
	for (int y = 0; y < n; ++y) {
		for (int x = 0; x < n; ++x) {
			const Square sq(x, y);
			if (!pos.isLegalMove(sq))
				continue;
			DBRecord rec;
			if (src.get_child(parentCtx, sq, rec, RECORD_MASK_ALL))
				children.emplace_back(sq, rec);
		}
	}
	return children;
}

} // namespace

std::string acp_to_utf8(std::string_view text) {
	if (text.empty())
		return {};
#ifdef _WIN32
	const int wideLen = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
	if (wideLen <= 0)
		return std::string(text);
	std::wstring wide(static_cast<size_t>(wideLen), L'\0');
	if (MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), wide.data(), wideLen) <= 0)
		return std::string(text);
	const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
	if (utf8Len <= 0)
		return std::string(text);
	std::string utf8(static_cast<size_t>(utf8Len), '\0');
	if (WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLen, utf8.data(), utf8Len, nullptr, nullptr) <= 0)
		return std::string(text);
	return utf8;
#else
	return std::string(text);
#endif
}

std::string utf8_to_acp(std::string_view utf8) {
	if (utf8.empty())
		return {};
#ifdef _WIN32
	const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	if (wideLen <= 0)
		return std::string(utf8);
	std::wstring wide(static_cast<size_t>(wideLen), L'\0');
	if (MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), wideLen) <= 0)
		return std::string(utf8);
	const int acpLen = WideCharToMultiByte(CP_ACP, 0, wide.data(), wideLen, nullptr, 0, nullptr, nullptr);
	if (acpLen <= 0)
		return std::string(utf8);
	std::string out(static_cast<size_t>(acpLen), '\0');
	if (WideCharToMultiByte(CP_ACP, 0, wide.data(), wideLen, out.data(), acpLen, nullptr, nullptr) <= 0)
		return std::string(utf8);
	return out;
#else
	return std::string(utf8);
#endif
}

std::string record_comment(const std::string& rawText) {
	std::string cmt = raw_comment_tail(rawText);
	return replace_all_str(std::move(cmt), "\b", "\n");
}

void record_set_comment(std::string& rawText, std::string_view commentUtf8) {
	std::string seg;
	if (has_board_text_segment(rawText)) {
		seg = rawText.substr(0, board_text_segment_end(rawText));
	}
	std::string cmt(commentUtf8);
	// Strip embedded NULs and normalize newlines into \b so comments stay single-line on disk.
	cmt.erase(std::remove(cmt.begin(), cmt.end(), '\0'), cmt.end());
	cmt = replace_all_str(std::move(cmt), "\r\n", "\n");
	cmt = replace_all_str(std::move(cmt), "\r", "\n");
	cmt = replace_all_str(std::move(cmt), "\n", "\b");
	cmt = trim_copy(std::move(cmt));
	if (!cmt.empty()) {
		if (!seg.empty())
			seg.push_back('\b');
		seg += cmt;
	}
	rawText = std::move(seg);
}

std::vector<std::pair<StonePos, std::string>> record_board_texts(const std::string& rawText) {
	std::vector<std::pair<StonePos, std::string>> out;
	if (!has_board_text_segment(rawText))
		return out;
	const size_t end = board_text_segment_end(rawText);
	std::string_view segment(rawText.data() + kBoardTextHeaderLen, end - kBoardTextHeaderLen);
	size_t start = 0;
	while (start <= segment.size()) {
		const size_t nl = segment.find('\n', start);
		std::string_view line = segment.substr(start, (nl == std::string_view::npos ? segment.size() : nl) - start);
		if (line.size() > 2) {
			const int cx = hex_char_to_coord(line[0]);
			const int cy = hex_char_to_coord(line[1]);
			if (cx >= 0 && cy >= 0) {
				if (line.back() == '\0')
					line.remove_suffix(1);
				out.push_back({StonePos{static_cast<int8_t>(cx), static_cast<int8_t>(cy)}, std::string(line.substr(2))});
			}
		}
		if (nl == std::string_view::npos)
			break;
		start = nl + 1;
	}
	return out;
}

void record_clear_board_texts(std::string& rawText) {
	if (!has_board_text_segment(rawText))
		return;
	const size_t end = board_text_segment_end(rawText);
	const size_t tailStart = (end < rawText.size()) ? end + 1 : rawText.size();
	rawText = rawText.substr(tailStart);
}

void record_set_board_text(std::string& rawText, int cx, int cy, std::string_view textUtf8) {
	std::string clean;
	clean.reserve(textUtf8.size());
	for (unsigned char c : textUtf8) {
		if (c == '\n' || c == '\r' || c == '\b' || c == '\0' || std::isspace(c))
			continue;
		clean.push_back(static_cast<char>(c));
	}

	std::vector<std::pair<StonePos, std::string>> pairs = record_board_texts(rawText);
	std::vector<std::pair<StonePos, std::string>> kept;
	for (auto& kv : pairs) {
		if (kv.first.x == cx && kv.first.y == cy)
			continue;
		if (!kv.second.empty())
			kept.emplace_back(kv.first, std::move(kv.second));
	}
	if (!clean.empty())
		kept.push_back({StonePos{static_cast<int8_t>(cx), static_cast<int8_t>(cy)}, std::move(clean)});

	const std::string tail = raw_comment_tail(rawText);
	if (kept.empty()) {
		rawText = tail;
		return;
	}
	std::string segment(kBoardTextHeader, kBoardTextHeaderLen);
	for (const auto& kv : kept) {
		segment.push_back(coord_to_hex_char(kv.first.x));
		segment.push_back(coord_to_hex_char(kv.first.y));
		segment.append(kv.second.c_str());
		segment.push_back('\n');
	}
	if (!tail.empty()) {
		segment.push_back('\b');
		segment += tail;
	}
	rawText = std::move(segment);
}

StonePos canonical_pos_for_point(const DBKey& rawParentKey, const DBKey& canonicalParentKey, int x, int y) {
	const int w = canonicalParentKey.boardWidth;
	const int h = canonicalParentKey.boardHeight;
	int keyTrans = 0;
	if (w > 0 && h > 0) {
		DBKey base = rawParentKey;
		if (base.stones.size() == base.num_stones()) {
			const size_t nb = base.numBlackStones;
			std::sort(base.stones.begin(), base.stones.begin() + nb);
			std::sort(base.stones.begin() + nb, base.stones.end());
			const int maxTrans = (w == h) ? 8 : 4;
			for (int t = 0; t < maxTrans; ++t) {
				DBKey cand = base;
				for (auto& st : cand.stones)
					st = apply_transform(st, w, h, t);
				std::sort(cand.stones.begin(), cand.stones.begin() + nb);
				std::sort(cand.stones.begin() + nb, cand.stones.end());
				if (cand.stones == canonicalParentKey.stones) {
					keyTrans = t;
					break;
				}
			}
		}
	}
	StonePos p = transform_point(x, y, w, h, keyTrans);
	for (int t = 1; t < 8; ++t) {
		if (!is_key_symmetry_momoku(canonicalParentKey, t))
			continue;
		const StonePos q = transform_point(p.x, p.y, w, h, t);
		if (canonical_point_less(q, p))
			p = q;
	}
	return p;
}

std::string display_label(const DBRecord& record) {
	std::string labelStr;
	const DBLabel label = record.label;
	if (label > 0) {
		labelStr.push_back(static_cast<char>(label));
		if (label == LABEL_WIN || label == LABEL_LOSE) {
			const int mateValue = -int(record.value);
			if ((label == LABEL_WIN && mateValue > 29500) || (label == LABEL_LOSE && mateValue < -29500)) {
				const int mateStep = 30000 + 1 - std::abs(mateValue);
				labelStr += std::to_string(mateStep);
			} else {
				labelStr.push_back('*');
			}
		}
	} else if (label == LABEL_NONE && record.bound() == BOUND_EXACT) {
		const float eval = static_cast<float>(-int(record.value));
		float winRate = 1.0f;
		if (eval < 29500.0f && eval > -29500.0f)
			winRate = 1.0f / (1.0f + std::exp(-eval / 200.0f));
		else if (eval <= -29500.0f)
			winRate = 0.0f;
		const int winRateLabel = std::clamp(int(winRate * 100.0f), 0, 99);
		labelStr = std::to_string(winRateLabel);
		labelStr.push_back('%');
	}
	return labelStr;
}

std::string format_db_key(const DBKey& key) {
	std::ostringstream os;
	switch (key.rule) {
	case Rule::FREESTYLE: os << 'f'; break;
	case Rule::STANDARD: os << 's'; break;
	case Rule::RENJU: os << 'r'; break;
	default: os << '?'; break;
	}
	os << '-' << int(key.boardWidth) << '-' << int(key.boardHeight) << '-';
	for (uint16_t i = 0; i < key.numBlackStones && i < key.stones.size(); ++i)
		os << char('a' + key.stones[i].x) << int(key.stones[i].y + 1);
	os << '-';
	for (size_t i = key.numBlackStones; i < key.stones.size(); ++i)
		os << char('a' + key.stones[i].x) << int(key.stones[i].y + 1);
	os << '-' << (key.sideToMove == P1 ? 'b' : 'w');
	return os.str();
}

void export_csv(const YXDBStorage& storage, std::ostream& out, Rule rule, bool filterCurrentRule, int boardSize) {
	out << "index,key,label,value,depth,bound,text\n";
	auto records = storage.snapshot();
	size_t count = 0;
	for (const auto& [key, rec] : records) {
		if (filterCurrentRule && (key.rule != rule || key.boardWidth != boardSize || key.boardHeight != boardSize))
			continue;
		out << count << ',' << format_db_key(key) << ',';
		if (rec.is_null())
			out << "(null)";
		else if (rec.label == LABEL_NONE)
			out << "(none)";
		else if (std::isprint(static_cast<unsigned char>(rec.label)) &&
				 !std::isspace(static_cast<unsigned char>(rec.label)))
			out << static_cast<char>(rec.label);
		else
			out << '(' << int(rec.label) << ')';
		out << ',' << int(rec.value) << ',' << rec.depth() << ',' << format_bound(rec.bound()) << ',';
		std::ostringstream qs;
		qs << std::quoted(rec.text);
		std::string escaped = qs.str();
		escaped = replace_all_str(std::move(escaped), "\n", "\\n");
		escaped = replace_all_str(std::move(escaped), "\b", "\\b");
		escaped.erase(std::remove(escaped.begin(), escaped.end(), '\0'), escaped.end());
		out << escaped << '\n';
		++count;
	}
}

size_t merge_storage(YXDBStorage& dst, const YXDBStorage& src, OverwriteRule owRule) {
	const auto records = src.snapshot();
	size_t writeCount = 0;
	for (const auto& [key, srcRecIn] : records) {
		DBRecord srcRec = srcRecIn;
		DBRecord oldRecord;
		const bool found = dst.get(key, oldRecord, RECORD_MASK_ALL);
		if (!found || check_overwrite(oldRecord, srcRec, owRule, 3, 0)) {
			// Merge old board texts and missing comment into incoming record.
			const auto oldTexts = record_board_texts(oldRecord.text);
			const auto srcTexts = record_board_texts(srcRec.text);
			std::set<std::pair<int, int>> haveSlot;
			for (const auto& kv : srcTexts)
				haveSlot.insert({kv.first.x, kv.first.y});
			for (const auto& kv : oldTexts) {
				if (!haveSlot.count({kv.first.x, kv.first.y}))
					record_set_board_text(srcRec.text, kv.first.x, kv.first.y, kv.second);
			}
			const std::string oldCmt = record_comment(oldRecord.text);
			const std::string newCmt = record_comment(srcRec.text);
			if (!oldCmt.empty() && newCmt.empty())
				record_set_comment(srcRec.text, oldCmt);
			dst.set(key, srcRec, RECORD_MASK_ALL);
			++writeCount;
		} else {
			const auto srcTexts = record_board_texts(srcRec.text);
			const auto oldTexts = record_board_texts(oldRecord.text);
			std::set<std::pair<int, int>> haveSlot;
			for (const auto& kv : oldTexts)
				haveSlot.insert({kv.first.x, kv.first.y});
			for (const auto& kv : srcTexts) {
				if (!haveSlot.count({kv.first.x, kv.first.y}))
					record_set_board_text(oldRecord.text, kv.first.x, kv.first.y, kv.second);
			}
			const std::string oldCmt = record_comment(oldRecord.text);
			const std::string newCmt = record_comment(srcRec.text);
			if (oldCmt.empty() && !newCmt.empty())
				record_set_comment(oldRecord.text, newCmt);
			dst.set(key, oldRecord, RECORD_MASK_TEXT);
		}
	}
	return writeCount;
}

size_t split_storage(const YXDBStorage& src, YXDBStorage& dst, const Position& startPos, Rule rule) {
	size_t written = 0;
	std::set<DBKey> visited;
	const uint16_t maxStones = src.max_stones(rule);
	const int boardSize = startPos.gameSize();

	auto copyKey = [&](const DBKey& key) {
		DBRecord rec;
		if (!src.get(key, rec, RECORD_MASK_ALL))
			return;
		DBRecord tmp;
		if (dst.get(key, tmp, RECORD_MASK_NONE))
			return;
		dst.set(key, rec, RECORD_MASK_ALL);
		++written;
	};

	// Copy path from root to current position (keys after each move, as Meter copyDatabasePathToRoot).
	{
		Position walk(boardSize, false, engine_rule_of(rule));
		for (int i = 0; i < startPos.cntMove(); ++i) {
			walk.make_move(startPos.moveAt(i));
			if (static_cast<uint16_t>(walk.cntMove()) <= maxStones)
				copyKey(construct_key(walk, rule));
		}
	}

	std::function<void(Position&, int)> walkBranch = [&](Position& p, int depth) {
		if (depth >= static_cast<int>(maxStones) || depth >= boardSize * boardSize)
			return;
		const DBKey nodeKey = construct_key(p, rule);
		if (!visited.insert(nodeKey).second)
			return;
		const int n = p.gameSize();
		for (int y = 0; y < n; ++y) {
			for (int x = 0; x < n; ++x) {
				const Square sq(x, y);
				if (!p.isLegalMove(sq))
					continue;
				p.make_move(sq);
				const DBKey childKey = construct_key(p, rule);
				DBRecord childRec;
				if (src.get(childKey, childRec, RECORD_MASK_NONE)) {
					copyKey(childKey);
					walkBranch(p, depth + 1);
				}
				p.undo();
			}
		}
	};

	Position rootStart(startPos);
	walkBranch(rootStart, startPos.cntMove());
	return written;
}

namespace {

enum LibFlag : uint8_t {
	LIB_MASK_TEXT = 0x01,
	LIB_MASK_NOMOVE = 0x02,
	LIB_MASK_START = 0x04,
	LIB_MASK_COMMENT = 0x08,
	LIB_MASK_TAG = 0x10,
	LIB_MASK_NOCHILD = 0x40,
	LIB_MASK_SIBLING = 0x80,
};

struct LibNodeData {
	bool isPass = true;
	Square move;
	uint8_t flag = 0;
	std::string text;
	std::string comment;
};

class RenlibStreamReader {
  public:
	explicit RenlibStreamReader(std::istream& in) {
		char buf[65536];
		while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
			const std::streamsize n = in.gcount();
			data.insert(data.end(), reinterpret_cast<const uint8_t*>(buf), reinterpret_cast<const uint8_t*>(buf) + n);
		}
		if (data.size() < 20)
			throw std::runtime_error("truncated lib file header");
		idx = 20; // skip 20-byte file header
	}

	bool hasNext() const {
		return idx + 1 < data.size();
	}

	uint8_t pop() {
		if (idx >= data.size())
			throw std::runtime_error("unexpected end of lib file");
		return data[idx++];
	}

	LibNodeData readNode() {
		const uint8_t moveByte = pop();
		const uint8_t flag = pop();
		LibNodeData node;
		node.isPass = (moveByte == 0);
		if (!node.isPass)
			node.move = Square(static_cast<int>(moveByte & 0x0F) - 1, static_cast<int>((moveByte & 0xF0) >> 4));
		node.flag = flag;

		if (flag & LIB_MASK_TEXT) {
			pop();
			pop(); // skip 0x00, 0x01 placeholder
		}
		if (flag & LIB_MASK_COMMENT)
			node.comment = readPairTerminated();
		if (flag & LIB_MASK_TEXT)
			node.text = readPairTerminated();
		return node;
	}

  private:
	std::vector<uint8_t> data;
	size_t idx = 0;

	std::string readPairTerminated() {
		std::string out;
		while (true) {
			const uint8_t b1 = pop();
			const uint8_t b2 = pop();
			if (b1)
				out.push_back(static_cast<char>(b1));
			if (b1 && b2)
				out.push_back(static_cast<char>(b2));
			if (!b1 || !b2)
				break;
		}
		return out;
	}
};

void lib_import_walk(Position& board, RenlibStreamReader& reader, const LibNodeData& rootNode,
					 const std::function<void(const Position&, bool, const std::string*, const std::string*)>& cb,
					 bool callCb, int depth) {
	if (depth > 2 * board.gameSize() * board.gameSize() + 64)
		throw std::runtime_error("lib tree too deep");

	LibNodeData cur = rootNode;
	while (true) {
		bool ignoreChildren = false;
		bool played = false;
		Square sq = cur.move;
		if (cur.isPass) {
			// Pass moves have no square; replay tree structure without a stone.
			ignoreChildren = false;
		} else if (sq.x() < 0 || sq.y() < 0 || sq.x() >= board.gameSize() ||
				   sq.y() >= board.gameSize()) {
			throw std::runtime_error("invalid move in lib");
		} else if (board[sq] == Empty) {
			board.make_move(sq);
			played = true;
			if (callCb)
				cb(board, (cur.flag & LIB_MASK_TAG) != 0, (cur.flag & LIB_MASK_TEXT) ? &cur.text : nullptr,
				   (cur.flag & LIB_MASK_COMMENT) ? &cur.comment : nullptr);
		} else {
			ignoreChildren = true;
		}

		if (!(cur.flag & LIB_MASK_NOCHILD)) {
			if (!reader.hasNext())
				throw std::runtime_error("missing child node in lib");
			LibNodeData childNode = reader.readNode();
			if (ignoreChildren || !callCb)
				lib_import_walk(board, reader, childNode, cb, false, depth + 1);
			else
				lib_import_walk(board, reader, childNode, cb, true, depth + 1);
		}

		if (played)
			board.undo();

		if (cur.flag & LIB_MASK_SIBLING) {
			if (!reader.hasNext())
				throw std::runtime_error("missing sibling node in lib");
			cur = reader.readNode();
		} else {
			break;
		}
	}
}

size_t lib_export_subtree(const YXDBStorage& src, std::ostream& out, Position& board, Rule rule, Square curMove,
						  bool hasCurMove, uint8_t curFlags, std::string curText, std::string curComment, int depth) {
	constexpr int MAX_DEPTH_GUARD = 225 * 2 + 64;
	if (depth > MAX_DEPTH_GUARD)
		throw std::runtime_error("database tree too deep for lib export");

	const auto children = query_db_children(src, board, rule);
	if (children.empty())
		curFlags |= LIB_MASK_NOCHILD;

	auto writeNode = [&](Square m, bool hasM, uint8_t flags, const std::string& text, const std::string& cmt) {
		if (!hasM) {
			out.put(static_cast<char>(0));
		} else {
			const uint8_t moveByte = static_cast<uint8_t>(((m.y() & 0x0F) << 4) | ((m.x() + 1) & 0x0F));
			out.put(static_cast<char>(moveByte));
		}
		if (!text.empty())
			flags |= LIB_MASK_TEXT;
		if (!cmt.empty())
			flags |= LIB_MASK_COMMENT;
		out.put(static_cast<char>(flags));

		if (flags & LIB_MASK_TEXT) {
			out.put(static_cast<char>(0x00));
			out.put(static_cast<char>(0x01));
		}
		if (flags & LIB_MASK_COMMENT) {
			out.put(static_cast<char>(0x08));
			for (unsigned char ch : cmt)
				out.put(static_cast<char>(ch));
			const size_t totalLen = 1 + cmt.size();
			if (totalLen % 2 == 1) {
				out.put(static_cast<char>(0x00));
			} else {
				out.put(static_cast<char>(0x00));
				out.put(static_cast<char>(0x00));
			}
		}
		if (flags & LIB_MASK_TEXT) {
			for (unsigned char ch : text)
				out.put(static_cast<char>(ch));
			if (text.size() % 2 == 1) {
				out.put(static_cast<char>(0x00));
			} else {
				out.put(static_cast<char>(0x00));
				out.put(static_cast<char>(0x00));
			}
		}
	};

	size_t nodeCount = 0;
	if (hasCurMove || !curText.empty() || !curComment.empty()) {
		writeNode(curMove, hasCurMove, curFlags, curText, curComment);
		++nodeCount;
	}
	if (children.empty())
		return nodeCount;

	DBRecord parentRec;
	const DBKey rawParent = construct_raw_key(board, rule);
	const DBKey canonParent = construct_key(board, rule);
	const bool hasParent = src.get(canonParent, parentRec, RECORD_MASK_TEXT);
	const auto boardTexts = hasParent ? record_board_texts(parentRec.text) : std::vector<std::pair<StonePos, std::string>>{};
	std::map<std::pair<int, int>, std::string> textByCanon;
	for (const auto& kv : boardTexts)
		textByCanon[{kv.first.x, kv.first.y}] = kv.second;

	const int n = board.gameSize();
	for (size_t i = 0; i < children.size(); ++i) {
		const Square sq = children[i].first;
		const DBRecord& rec = children[i].second;
		uint8_t nextFlags = (i + 1 < children.size()) ? LIB_MASK_SIBLING : 0;
		std::string nextText;
		std::string nextComment;

		if (hasParent) {
			const StonePos canonPt = canonical_pos_for_point(rawParent, canonParent, sq.x(), sq.y());
			auto it = textByCanon.find({canonPt.x, canonPt.y});
			if (it != textByCanon.end())
				nextText = it->second;
		}
		if (!rec.is_null()) {
			std::string dl = to_upper_ascii_str(display_label(rec));
			nextText += dl;
			nextComment = record_comment(rec.text);
		}

		if (sq.x() >= 0 && sq.y() >= 0 && sq.x() < n && sq.y() < n && board[sq] == Empty) {
			board.make_move(sq);
			nodeCount += lib_export_subtree(src, out, board, rule, sq, true, nextFlags, nextText, nextComment, depth + 1);
			board.undo();
		}
	}
	return nodeCount;
}

} // namespace

size_t import_lib(YXDBStorage& dst, std::istream& libStream, Rule rule, int boardSize) {
	if (boardSize <= 0 || boardSize > 15)
		throw std::runtime_error("lib import supports board size up to 15 only");
	RenlibStreamReader reader(libStream);
	if (!reader.hasNext())
		throw std::runtime_error("no root node in lib");
	LibNodeData rootNode = reader.readNode();
	// Old Renlib files may start with a ROOT pass marker.
	if (rootNode.isPass && reader.hasNext())
		rootNode = reader.readNode();

	Position board(boardSize, false, engine_rule_of(rule));
	size_t writeCount = 0;

	auto callback = [&](const Position& pos, bool /*hasTag*/, const std::string* text, const std::string* comment) {
		const DBKey key = construct_key(pos, rule);
		DBRecord oldRecord;
		const bool hasOld = dst.get(key, oldRecord, RECORD_MASK_ALL);
		const int ply = pos.cntMove();

		if (!text && !comment) {
			if (!hasOld) {
				dst.set(key, DBRecord{LABEL_NONE}, RECORD_MASK_LVDB);
				++writeCount;
			}
			return;
		}

		DBRecord newRecord{LABEL_NONE};
		DBRecordMask mask = RECORD_MASK_NONE;

		if (text) {
			mask = static_cast<DBRecordMask>(mask | RECORD_MASK_LVDB);
			const std::string& t = *text;
			if (!t.empty()) {
				if (t[0] == 'W' || t[0] == 'w') {
					newRecord.label = LABEL_WIN;
					if (t.size() > 1) {
						const int mateStepFromRoot = std::atoi(t.c_str() + 1);
						if (mateStepFromRoot > ply) {
							newRecord.value = static_cast<DBValue>(-30000 + (mateStepFromRoot - ply));
							newRecord.set_depth_bound(0, BOUND_EXACT);
						}
					}
				} else if (t[0] == 'L' || t[0] == 'l') {
					newRecord.label = LABEL_LOSE;
					if (t.size() > 1) {
						const int mateStepFromRoot = std::atoi(t.c_str() + 1);
						if (mateStepFromRoot > ply) {
							newRecord.value = static_cast<DBValue>(30000 - (mateStepFromRoot - ply));
							newRecord.set_depth_bound(0, BOUND_EXACT);
						}
					}
				} else if (t[0] == 'D' || t[0] == 'd') {
					newRecord.label = LABEL_DRAW;
				} else if (t[0] == 'X' || t[0] == 'x') {
					newRecord.label = LABEL_BLOCKMOVE;
				} else if (t[0] == '!') {
					newRecord.label = LABEL_FORCEMOVE;
				} else if (t[0] == 'a') {
					newRecord.label = LABEL_WIN;
				} else if (t[0] == 'c') {
					newRecord.label = LABEL_LOSE;
				} else if ((t[0] == 'v' || t[0] == 'm') && t.size() > 1) {
					newRecord.label = LABEL_NONE;
					const int value = std::clamp(std::atoi(t.c_str() + 1), -6000, 6000);
					newRecord.value = static_cast<DBValue>(t[0] == 'v' ? -value : value);
					newRecord.set_depth_bound(0, BOUND_EXACT);
				} else if (ply > 0 && !t.empty() && t.back() != '%') {
					// Treat as board label text: write on parent record at the move that led here.
					const std::string textUtf8 = lib_text_to_utf8(t);
					const Square lastSq = pos.moveAt(ply - 1);
					Position parentPos(pos);
					parentPos.undo();
					const DBKey parentRaw = construct_raw_key(parentPos, rule);
					const DBKey parentKey = construct_key(parentPos, rule);
					DBRecord parentRec;
					if (!dst.get(parentKey, parentRec, RECORD_MASK_ALL))
						parentRec = DBRecord{LABEL_NONE};
					const StonePos canonPt =
						canonical_pos_for_point(parentRaw, parentKey, lastSq.x(), lastSq.y());
					record_set_board_text(parentRec.text, canonPt.x, canonPt.y, textUtf8);
					dst.set(parentKey, parentRec, RECORD_MASK_ALL);
				}
			}
		}

		if (comment) {
			std::string newCmt = trim_copy(lib_text_to_utf8(*comment));
			newCmt = replace_all_str(std::move(newCmt), "\r\n", "\n");
			if (!newCmt.empty()) {
				std::string cmt = hasOld ? record_comment(oldRecord.text) : std::string();
				if (!cmt.empty()) {
					cmt.push_back('\b');
					cmt += newCmt;
				} else {
					cmt = newCmt;
				}
				record_set_comment(newRecord.text, cmt);
			}
			mask = static_cast<DBRecordMask>(mask | RECORD_MASK_TEXT);
		}

		if (!hasOld || check_overwrite(oldRecord, newRecord, OverwriteRule::BetterValue)) {
			dst.set(key, newRecord, mask);
			++writeCount;
		}
	};

	lib_import_walk(board, reader, rootNode, callback, true, 0);
	return writeCount;
}

size_t export_lib(const YXDBStorage& src, std::ostream& out, const Position& startPos, Rule rule) {
	if (startPos.gameSize() > 15)
		throw std::runtime_error("lib export supports board size up to 15 only");

	static const uint8_t header[20] = {
		0xff, 0x52, 0x65, 0x6E, 0x4C, 0x69, 0x62, 0xff,
		3,    0,    0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0xff, 0xff, 0xff, 0xff};
	for (uint8_t b : header)
		out.put(static_cast<char>(b));

	Position boardCopy(startPos);
	// Write leading trunk moves except the last one (Meter RenlibWriter::exportDatabase).
	for (int i = 0; i < startPos.cntMove() - 1; ++i) {
		const Square m = startPos.moveAt(i);
		const uint8_t moveByte = static_cast<uint8_t>(((m.y() & 0x0F) << 4) | ((m.x() + 1) & 0x0F));
		out.put(static_cast<char>(moveByte));
		out.put(static_cast<char>(0));
	}

	const bool hasCurMove = (startPos.cntMove() > 0);
	const Square curMove = hasCurMove ? startPos.moveAt(startPos.cntMove() - 1) : Square(0, 0);
	std::string curText;
	std::string curComment;
	DBRecord rec;
	if (src.get(construct_key(boardCopy, rule), rec, RECORD_MASK_ALL) && !rec.is_null()) {
		curText = to_upper_ascii_str(display_label(rec));
		curComment = record_comment(rec.text);
	}

	return lib_export_subtree(src, out, boardCopy, rule, curMove, hasCurMove, 0, curText, curComment, 0);
}

} // namespace Database
