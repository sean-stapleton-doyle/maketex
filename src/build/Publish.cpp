#include "maketex/build/Publish.h"

#include "maketex/Build.h"
#include "maketex/NewFile.h"
#include "maketex/RegularFile.h"
#include "maketex/StateDatabase.h"
#include "maketex/build/TexSystemRoots.h"

#ifdef _WIN32
#include <process.h> // _getpid
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <string>
#include <system_error>
#include <tuple>

namespace fs = std::filesystem;

namespace maketex::build {

std::string publishedStamp(const fs::path& outDir, const fs::path& destDir,
    std::string_view jobName)
{
    std::string stamp;
    for (const char* ext : { ".pdf", ".synctex.gz" }) {
        fs::path src = outDir / (std::string(jobName) + ext);
        fs::path dest = destDir / (std::string(jobName) + ext);
        std::error_code ec;
        if (!fs::is_regular_file(src, ec))
            continue;
        auto sTok = fileStampToken(src);
        auto dTok = fileStampToken(dest);
        if (sTok.empty() || dTok.empty())
            return { }; // missing published file
        stamp += ext;
        stamp += '=';
        stamp += sTok;
        stamp += '/';
        stamp += dTok;
        stamp += ';';
    }
    return stamp;
}

bool canReusePublished(bool upToDate,
    const std::optional<std::string>& recordedStamp,
    std::string_view currentStamp)
{
    return upToDate && recordedStamp && !currentStamp.empty()
        && *recordedStamp == currentStamp;
}

std::vector<fs::path> publishResultArtifacts(const BuildContext& context,
    bool upToDate, StateDatabase& stateDb, std::vector<PublishFailure>* failures)
{
    const auto& outDir = context.outDir;
    const auto destDir = context.sourceDir();
    const auto resolvedJob = context.resolvedJobName();
    auto recorded = stateDb.getJobMeta(resolvedJob, "published_stamp");
    auto nowStamp = upToDate ? publishedStamp(outDir, destDir, resolvedJob) : std::string { };
    if (canReusePublished(upToDate, recorded, nowStamp)) {
        std::vector<fs::path> reused;
        for (const char* ext : { ".pdf", ".synctex.gz" }) {
            fs::path dest = destDir / (resolvedJob + ext);
            std::error_code ec;
            if (fs::is_regular_file(dest, ec))
                reused.push_back(std::move(dest));
        }
        return reused;
    }
    std::vector<PublishFailure> failed;
    auto published = publishArtifacts(outDir, destDir, resolvedJob, context.readGuard, &failed);
    if (!failed.empty()) {
        // No stamp: it would vouch for the old copy still in place, and the
        // next build would take that for this one's.
        if (failures)
            std::ranges::move(failed, std::back_inserter(*failures));
        return published;
    }
    if (auto fresh = publishedStamp(outDir, destDir, resolvedJob); !fresh.empty())
        stateDb.setJobMeta(resolvedJob, "published_stamp", fresh);
    return published;
}

} // namespace maketex::build

namespace maketex {

namespace {

    // Whether a and b hold the same bytes, both read as RegularFile through
    // guard: what cannot be read is not the same.
    bool sameContent(const fs::path& a, const fs::path& b, const ReadGuard& guard)
    {
        std::error_code ecA;
        std::error_code ecB;
        auto sizeA = fs::file_size(a, ecA);
        auto sizeB = fs::file_size(b, ecB);
        if (ecA || ecB || sizeA != sizeB)
            return false;
        auto fa = RegularFile::open(a, guard, RegularFile::Mode::Binary);
        auto fb = RegularFile::open(b, guard, RegularFile::Mode::Binary);
        if (!fa || !fb)
            return false;
        auto& sa = fa->stream();
        auto& sb = fb->stream();
        std::array<char, 65536> ba;
        std::array<char, 65536> bb;
        while (sa && sb) {
            sa.read(ba.data(), ba.size());
            sb.read(bb.data(), bb.size());
            if (sa.gcount() != sb.gcount()
                || !std::equal(ba.begin(), ba.begin() + sa.gcount(), bb.begin()))
                return false;
        }
        return sa.eof() && sb.eof() && !fa->readError() && !fb->readError();
    }

    // Copies src over dest through a temp file beside dest, renamed over
    // it: a viewer refreshing mid-publish sees old or new, never a torn
    // file. src is read as RegularFile and the temp file made as NewFile,
    // both through guard, so a link at either name is never followed.
    // dest gets src's mode, as copy_file gave it.
    std::error_code publishOne(const fs::path& src, const fs::path& dest, const ReadGuard& guard)
    {
        auto in = RegularFile::open(src, guard, RegularFile::Mode::Binary);
        if (!in)
            return in.error();
        // The temp name carries the pid so two processes publishing at once
        // never write the same temp file.
        fs::path tmp = dest;
#ifdef _WIN32
        tmp += ".maketex-tmp-" + std::to_string(::_getpid());
#else
        tmp += ".maketex-tmp-" + std::to_string(::getpid());
#endif
        std::error_code ec;
        auto mode = fs::status(src, ec).permissions();
        auto out = NewFile::create(tmp, guard, NewFile::IfExists::Replace, ec ? NewFile::kDefaultMode : mode);
        if (!out)
            return out.error();
        const auto expected = fs::file_size(src, ec);
        std::uintmax_t copied = 0;
        std::array<char, 65536> buffer;
        while (in->stream()) {
            in->stream().read(buffer.data(), buffer.size());
            out->stream().write(buffer.data(), in->stream().gcount());
            copied += static_cast<std::uintmax_t>(in->stream().gcount());
        }
        // A read error ends the stream as the end of the file does: never
        // put half a PDF in place of a whole one.
        if (ec || copied != expected) {
            std::ignore = out->close();
            std::error_code ignored;
            fs::remove(tmp, ignored);
            return ec ? ec : std::make_error_code(std::errc::io_error);
        }
        return out->renameTo(dest.filename());
    }

} // namespace

std::vector<fs::path> publishArtifacts(const fs::path& outDir,
    const fs::path& destDir, const std::string& jobName, const ReadGuard& guard,
    std::vector<PublishFailure>* failures)
{
    std::vector<fs::path> published;
    std::error_code ec;
    if (fs::equivalent(outDir, destDir, ec))
        return published;

    for (const char* ext : { ".pdf", ".synctex.gz" }) {
        fs::path src = outDir / (jobName + ext);
        if (!fs::is_regular_file(src, ec))
            continue;
        fs::path dest = destDir / (jobName + ext);
        // Already published from this build: copying again would only bump
        // the mtime and make PDF viewers reload for nothing. Publish
        // failures are non-fatal (the build already succeeded).
        auto error = sameContent(src, dest, guard) ? std::error_code { } : publishOne(src, dest, guard);
        if (!error)
            published.push_back(std::move(dest));
        else if (failures)
            failures->push_back({ .path = std::move(dest), .error = error });
    }
    return published;
}

} // namespace maketex
