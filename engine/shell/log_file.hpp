// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

namespace atlan::shell {
// A debugging aid: every line of one run of the app, written as it happens to DIRECTORY/session-YYYYMMDD-HHMMSS.log
// and flushed line by line, so the file is complete up to a crash or exit (until close()). Each line is prefixed with the seconds
// since the file was opened. Opening removes all but the newest `keep - 1` earlier session logs in the directory.
// Other logs of the same run (perf, net) go to the same directory with the same stamp (prepare_log).
// Safe to call from several threads. A file that cannot be opened makes write() a no-op.
// The time a run's log files are named by, YYYYMMDD-HHMMSS in local time.
[[nodiscard]] std::string log_stamp();
// DIRECTORY/PREFIX-STAMP.log, after creating DIRECTORY and removing all but the newest `keep - 1` earlier PREFIX-*.log
// files in it. Empty if the directory cannot be created.
[[nodiscard]] std::string prepare_log(const std::string& directory, const std::string& prefix, const std::string& stamp,
                                      std::size_t keep = 5);

class SessionLogFile {
public:
    SessionLogFile() = default;
    ~SessionLogFile();
    SessionLogFile(const SessionLogFile&) = delete;
    SessionLogFile& operator=(const SessionLogFile&) = delete;
    // False if the directory or the file cannot be created.
    bool open(const std::string& directory, std::size_t keep = 5);
    // Ends the file; later lines are dropped until open() starts a new one.
    void close();
    // The stamp in the file's name (empty before open): other logs of the run take the same one.
    void write(std::string_view line);
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    [[nodiscard]] std::string stamp() const;
private:
    mutable std::mutex mutex_;
    std::FILE* file_{};
    std::string path_, stamp_;
    std::chrono::steady_clock::time_point opened_{};
};
}
