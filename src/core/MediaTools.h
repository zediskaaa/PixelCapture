#pragma once

#include "Types.h"

#include <functional>

namespace pc {

struct MediaInfo {
    Size size;
    double fps = 0;
    double duration = 0;      // seconds
    std::string videoCodec;
    std::string pixelFormat;
    std::vector<std::string> audioTracks;  // codec names
    uint64_t fileBytes = 0;
};

MediaInfo probeMedia(const std::filesystem::path& file);

struct VerifyResult {
    bool ok = false;
    std::string problem;
    MediaInfo info;
};
// Checks that the file opens, reports a duration and decodes at its start and near its end.
VerifyResult verifyRecording(const std::filesystem::path& file);

// Copies all streams into another container without re-encoding. `progress` gets 0..1 and may
// return false to cancel. The output is removed again on failure.
void remux(const std::filesystem::path& input, const std::filesystem::path& output,
           const std::function<bool(double)>& progress = {});

struct Picture {
    Size size;
    std::vector<uint8_t> bgra;
};
// A decoded frame roughly 10 % into the file, scaled down to `maxWidth`.
Picture extractThumbnail(const std::filesystem::path& file, int maxWidth);

void writePng(const std::filesystem::path& file, const Picture& picture);

// First free name in the style "name.ext", "name (2).ext", ...
std::filesystem::path uniquePath(const std::filesystem::path& wanted);
std::wstring timestampedName(const std::wstring& prefix);

// While a recording runs, a journal file names it. A journal left behind by a process that no
// longer exists marks an interrupted recording.
struct JournalEntry {
    std::filesystem::path journal;
    std::filesystem::path recording;
    Container container = Container::Mkv;
};
std::filesystem::path writeJournal(const std::filesystem::path& dir, const std::filesystem::path& recording, Container container);
std::vector<JournalEntry> findInterrupted(const std::filesystem::path& dir);
// Rebuilds the index of an interrupted recording and returns the repaired file. The original is
// deleted only after the repaired copy has been verified.
std::filesystem::path recoverRecording(const JournalEntry& entry);

}  // namespace pc
