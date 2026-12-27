#include "storage/Mp4SegmentFileWriter.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

#include "core/Logger.hpp"

namespace gmsl {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kTimescale = 90'000;
constexpr int kNalSps = 7;
constexpr int kNalPps = 8;
constexpr int kNalAud = 9;

void u8(Bytes& b, std::uint32_t v) { b.push_back(static_cast<std::uint8_t>(v)); }
void u16(Bytes& b, std::uint32_t v) {
    u8(b, (v >> 8) & 0xFF);
    u8(b, v & 0xFF);
}
void u32(Bytes& b, std::uint32_t v) {
    u16(b, (v >> 16) & 0xFFFF);
    u16(b, v & 0xFFFF);
}
void u64(Bytes& b, std::uint64_t v) {
    u32(b, static_cast<std::uint32_t>(v >> 32));
    u32(b, static_cast<std::uint32_t>(v & 0xFFFFFFFF));
}
void zeros(Bytes& b, std::size_t n) { b.insert(b.end(), n, 0); }
void text(Bytes& b, const char* s) { b.insert(b.end(), s, s + 4); }
void append(Bytes& b, const Bytes& other) { b.insert(b.end(), other.begin(), other.end()); }

/// box(type, payload) with a 32-bit size header.
Bytes box(const char* type, const Bytes& payload) {
    Bytes b;
    u32(b, static_cast<std::uint32_t>(payload.size() + 8));
    text(b, type);
    append(b, payload);
    return b;
}
/// Full box: payload is preceded by version and 24-bit flags.
Bytes fullBox(const char* type, std::uint8_t version, std::uint32_t flags, const Bytes& payload) {
    Bytes p;
    u32(p, (static_cast<std::uint32_t>(version) << 24) | flags);
    append(p, payload);
    return box(type, p);
}
Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes b;
    for (const auto& p : parts) append(b, p);
    return b;
}
void identityMatrix(Bytes& b) {
    for (std::uint32_t v : {0x00010000u, 0u, 0u, 0u, 0x00010000u, 0u, 0u, 0u, 0x40000000u}) u32(b, v);
}
std::int64_t toTicks(std::int64_t us) { return us * kTimescale / 1'000'000; }

Bytes avcC(const Bytes& sps, const Bytes& pps) {
    if (sps.size() < 4 || pps.empty()) throw std::logic_error("MP4: missing SPS/PPS");
    Bytes p;
    u8(p, 1);       // configurationVersion
    u8(p, sps[1]);  // profile
    u8(p, sps[2]);  // compatibility
    u8(p, sps[3]);  // level
    u8(p, 0xFF);    // 4-byte NAL lengths
    u8(p, 0xE1);    // one SPS
    u16(p, static_cast<std::uint32_t>(sps.size()));
    append(p, sps);
    u8(p, 1);  // one PPS
    u16(p, static_cast<std::uint32_t>(pps.size()));
    append(p, pps);
    return box("avcC", p);
}

Bytes stsd(int width, int height, const Bytes& sps, const Bytes& pps) {
    Bytes e;
    zeros(e, 6);
    u16(e, 1);  // data reference index
    zeros(e, 16);
    u16(e, static_cast<std::uint32_t>(width));
    u16(e, static_cast<std::uint32_t>(height));
    u32(e, 0x00480000);  // 72 dpi
    u32(e, 0x00480000);
    u32(e, 0);
    u16(e, 1);  // frame count
    zeros(e, 32);  // compressor name
    u16(e, 0x0018);  // depth
    u16(e, 0xFFFF);
    append(e, avcC(sps, pps));
    Bytes p;
    u32(p, 1);
    append(p, box("avc1", e));
    return fullBox("stsd", 0, 0, p);
}

Bytes moovBox(int width, int height, const Bytes& stbl, std::int64_t duration, bool fragmented) {
    Bytes url = fullBox("url ", 0, 1, {});
    Bytes p;
    u32(p, 1);
    append(p, url);
    const Bytes dinf = box("dinf", fullBox("dref", 0, 0, p));
    Bytes vmhd;
    zeros(vmhd, 8);
    const Bytes minf = box("minf", concat({fullBox("vmhd", 0, 1, vmhd), dinf, box("stbl", stbl)}));

    const auto duration32 = static_cast<std::uint32_t>(std::min<std::int64_t>(duration, std::numeric_limits<std::uint32_t>::max()));
    p.clear();
    u32(p, 0);  // creation
    u32(p, 0);  // modification
    u32(p, kTimescale);
    u32(p, duration32);
    u16(p, 0x55C4);  // language "und"
    u16(p, 0);
    const Bytes mdhd = fullBox("mdhd", 0, 0, p);
    p.clear();
    u32(p, 0);
    text(p, "vide");
    zeros(p, 12);
    const char name[] = "VideoHandler";
    p.insert(p.end(), name, name + sizeof(name));
    const Bytes hdlr = fullBox("hdlr", 0, 0, p);
    const Bytes mdia = box("mdia", concat({mdhd, hdlr, minf}));

    p.clear();
    u32(p, 0);
    u32(p, 0);
    u32(p, 1);  // track id
    u32(p, 0);
    u32(p, duration32);
    zeros(p, 8);
    u16(p, 0);  // layer
    u16(p, 0);  // alternate group
    u16(p, 0);  // volume
    u16(p, 0);
    identityMatrix(p);
    u32(p, static_cast<std::uint32_t>(width) << 16);
    u32(p, static_cast<std::uint32_t>(height) << 16);
    const Bytes trak = box("trak", concat({fullBox("tkhd", 0, 3, p), mdia}));

    p.clear();
    u32(p, 0);
    u32(p, 0);
    u32(p, kTimescale);
    u32(p, duration32);
    u32(p, 0x00010000);  // rate 1.0
    u16(p, 0x0100);      // volume 1.0
    zeros(p, 10);
    identityMatrix(p);
    zeros(p, 24);
    u32(p, 2);  // next track id
    Bytes moov = concat({fullBox("mvhd", 0, 0, p), trak});
    if (fragmented) {
        p.clear();
        u32(p, 1);     // track id
        u32(p, 1);     // sample description
        zeros(p, 12);  // no defaults: every sample carries its duration, size and flags
        append(moov, box("mvex", fullBox("trex", 0, 0, p)));
    }
    return box("moov", moov);
}

/// Sample table of the fragmented file: the samples are described by each moof.
Bytes emptyStbl(int width, int height, const Bytes& sps, const Bytes& pps) {
    const Bytes none(4, 0);  // entry count 0
    return concat({stsd(width, height, sps, pps), fullBox("stts", 0, 0, none), fullBox("stsc", 0, 0, none),
                   fullBox("stsz", 0, 0, Bytes(8, 0)), fullBox("stco", 0, 0, none)});
}

}  // namespace

std::vector<std::pair<std::size_t, std::size_t>> splitAnnexB(const std::vector<std::uint8_t>& d) {
    std::vector<std::pair<std::size_t, std::size_t>> nals;
    std::size_t nalStart = 0;
    bool inNal = false;
    for (std::size_t i = 0; i + 2 < d.size();) {
        if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) {
            if (inNal) {
                std::size_t end = i;
                while (end > nalStart && d[end - 1] == 0) --end;  // zero_byte of the next start code
                nals.emplace_back(nalStart, end - nalStart);
            }
            nalStart = i + 3;
            inNal = true;
            i += 3;
        } else {
            ++i;
        }
    }
    if (inNal && nalStart < d.size()) nals.emplace_back(nalStart, d.size() - nalStart);
    return nals;
}

void Mp4SegmentFileWriter::put(std::ostream& out, const std::vector<std::uint8_t>& bytes) {
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    position_ += bytes.size();
}

void Mp4SegmentFileWriter::beginMedia(std::ostream& out, const SegmentInfo& info) {
    if (info.width <= 0 || info.height <= 0) throw std::invalid_argument("MP4: segment needs frame dimensions");
    width_ = info.width;
    height_ = info.height;
    sps_.clear();
    pps_.clear();
    samples_.clear();
    pending_.clear();
    fragmentFirst_ = 0;
    fragmentCount_ = 0;
    nextDts_ = 0;
    position_ = 0;

    Bytes ftypPayload;
    text(ftypPayload, "isom");
    u32(ftypPayload, 0x200);
    text(ftypPayload, "isom");
    text(ftypPayload, "iso6");
    text(ftypPayload, "avc1");
    text(ftypPayload, "mp41");
    put(out, box("ftyp", ftypPayload));

    // Becomes the header of one big mdat on close (64-bit size: long segments cannot overflow).
    mdatStart_ = position_;
    put(out, box("free", Bytes(8, 0)));
}

void Mp4SegmentFileWriter::writeMedia(std::ostream&, const EncodedPacket& packet) {
    const std::uint64_t offset = pending_.size();
    std::uint32_t sampleSize = 0;
    for (const auto& [start, size] : splitAnnexB(packet.data)) {
        if (size == 0) continue;
        const int type = packet.data[start] & 0x1F;
        const auto* begin = packet.data.data() + start;
        // Parameter sets live in avcC, so samples need not repeat them.
        if (type == kNalSps) {
            if (sps_.empty()) sps_.assign(begin, begin + size);
            continue;
        }
        if (type == kNalPps) {
            if (pps_.empty()) pps_.assign(begin, begin + size);
            continue;
        }
        if (type == kNalAud) continue;
        u32(pending_, static_cast<std::uint32_t>(size));
        pending_.insert(pending_.end(), begin, begin + size);
        sampleSize += static_cast<std::uint32_t>(size + 4);
    }
    samples_.push_back({offset, sampleSize, packet.pts, packet.keyframe});
}

void Mp4SegmentFileWriter::writeFragment(std::ostream& out) {
    const std::size_t count = samples_.size() - fragmentFirst_;
    if (count == 0 || sps_.empty() || pps_.empty()) return;  // a segment starts with parameter sets

    // Same timeline as in finishMedia(), but for this fragment only.
    std::vector<std::int64_t> sorted;
    sorted.reserve(count);
    for (std::size_t i = fragmentFirst_; i < samples_.size(); ++i) sorted.push_back(toTicks(samples_[i].ptsUs));
    std::sort(sorted.begin(), sorted.end());
    if (fragmentCount_ == 0) {
        baseTicks_ = sorted.front();
        put(out, moovBox(width_, height_, emptyStbl(width_, height_, sps_, pps_), 0, true));
    }

    std::vector<std::int64_t> dts;
    dts.reserve(count);
    for (const std::int64_t pts : sorted) {
        dts.push_back(std::max(pts - baseTicks_, nextDts_));
        nextDts_ = dts.back() + 1;
    }

    Bytes run;
    std::int64_t duration = kTimescale / 30;
    for (std::size_t i = 0; i < count; ++i) {
        const Sample& sample = samples_[fragmentFirst_ + i];
        // The last duration is a guess; the next fragment states its own start time.
        if (i + 1 < count) duration = dts[i + 1] - dts[i];
        u32(run, static_cast<std::uint32_t>(duration));
        u32(run, sample.size);
        u32(run, sample.keyframe ? 0x02000000 : 0x01010000);  // sync sample / depends on others
        u32(run, static_cast<std::uint32_t>(static_cast<std::int32_t>(toTicks(sample.ptsUs) - baseTicks_ - dts[i])));
    }

    Bytes p;
    u32(p, ++fragmentCount_);
    const Bytes mfhd = fullBox("mfhd", 0, 0, p);
    p.clear();
    u32(p, 1);  // track id
    const Bytes tfhd = fullBox("tfhd", 0, 0x020000, p);  // offsets count from the moof
    p.clear();
    u64(p, static_cast<std::uint64_t>(dts.front()));
    const Bytes tfdt = fullBox("tfdt", 1, 0, p);
    // moof[mfhd traf[tfhd tfdt trun]], then the 8-byte mdat header, then the first sample.
    const std::size_t trunSize = 8 + 4 + 4 + 4 + run.size();
    const std::size_t moofSize = 8 + mfhd.size() + 8 + tfhd.size() + tfdt.size() + trunSize;
    p.clear();
    u32(p, static_cast<std::uint32_t>(count));
    u32(p, static_cast<std::uint32_t>(moofSize + 8));
    append(p, run);
    const Bytes trun = fullBox("trun", 1, 0x000F01, p);  // data offset; duration, size, flags, signed offset
    put(out, box("moof", concat({mfhd, box("traf", concat({tfhd, tfdt, trun}))})));

    Bytes header;
    u32(header, static_cast<std::uint32_t>(pending_.size() + 8));
    text(header, "mdat");
    put(out, header);
    for (std::size_t i = fragmentFirst_; i < samples_.size(); ++i) samples_[i].offset += position_;
    put(out, pending_);
    pending_.clear();
    fragmentFirst_ = samples_.size();
}

void Mp4SegmentFileWriter::finishMedia(std::ostream& out) {
    writeFragment(out);
    const std::uint64_t mdatSize = position_ - mdatStart_;
    if (samples_.empty() || sps_.empty() || pps_.empty())
        LOG_WARN("storage", "MP4 segment without samples or parameter sets; no index written");
    else
        writeIndex(out);

    // Only once the index is written does the file stop being a fragmented one: if this
    // fails or the process dies before the last write, the fragments still play.
    out.flush();
    if (!out) throw std::runtime_error("cannot write the MP4 index (disk full?)");
    Bytes header;
    u32(header, 1);  // the size follows the type
    text(header, "mdat");
    u64(header, mdatSize);
    out.seekp(static_cast<std::streamoff>(mdatStart_));
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    out.seekp(0, std::ios::end);
}

void Mp4SegmentFileWriter::writeIndex(std::ostream& out) {
    // Packets arrive in decode order. Sorted pts gives the decode timeline; the
    // difference to each sample's pts becomes its composition offset (B-frames).
    std::vector<std::int64_t> sortedPts;
    sortedPts.reserve(samples_.size());
    for (const auto& s : samples_) sortedPts.push_back(s.ptsUs);
    std::sort(sortedPts.begin(), sortedPts.end());
    const std::int64_t base = toTicks(sortedPts.front());

    Bytes sttsEntries, cttsEntries, stssEntries, stszEntries, co64Entries;
    std::uint32_t sttsCount = 0, cttsCount = 0, keyCount = 0;
    std::int64_t runDuration = -1;
    std::uint32_t runLength = 0;
    std::int64_t trackDuration = 0;
    bool hasReorder = false;
    std::int64_t lastDuration = kTimescale / 30;

    auto flushStts = [&] {
        if (runLength == 0) return;
        u32(sttsEntries, runLength);
        u32(sttsEntries, static_cast<std::uint32_t>(runDuration));
        ++sttsCount;
    };
    for (std::size_t i = 0; i < samples_.size(); ++i) {
        const std::int64_t dts = toTicks(sortedPts[i]) - base;
        std::int64_t duration = lastDuration;
        if (i + 1 < samples_.size()) {
            duration = std::max<std::int64_t>(toTicks(sortedPts[i + 1]) - base - dts, 1);
            lastDuration = duration;
        }
        trackDuration += duration;
        if (duration != runDuration) {
            flushStts();
            runDuration = duration;
            runLength = 0;
        }
        ++runLength;

        const std::int64_t offset = toTicks(samples_[i].ptsUs) - base - dts;
        if (offset != 0) hasReorder = true;
        u32(cttsEntries, 1);
        u32(cttsEntries, static_cast<std::uint32_t>(static_cast<std::int32_t>(offset)));
        ++cttsCount;

        if (samples_[i].keyframe) {
            u32(stssEntries, static_cast<std::uint32_t>(i + 1));
            ++keyCount;
        }
        u32(stszEntries, samples_[i].size);
        u64(co64Entries, samples_[i].offset);
    }
    flushStts();

    const auto sampleCount = static_cast<std::uint32_t>(samples_.size());
    Bytes p;
    u32(p, sttsCount);
    append(p, sttsEntries);
    Bytes stbl = concat({stsd(width_, height_, sps_, pps_), fullBox("stts", 0, 0, p)});
    if (hasReorder) {
        p.clear();
        u32(p, cttsCount);
        append(p, cttsEntries);
        append(stbl, fullBox("ctts", 1, 0, p));  // version 1: signed offsets
    }
    p.clear();
    u32(p, keyCount);
    append(p, stssEntries);
    append(stbl, fullBox("stss", 0, 0, p));
    p.clear();
    u32(p, 1);  // one sample per chunk, for every chunk
    u32(p, 1);
    u32(p, 1);
    u32(p, 1);
    append(stbl, fullBox("stsc", 0, 0, p));
    p.clear();
    u32(p, 0);  // sizes vary
    u32(p, sampleCount);
    append(p, stszEntries);
    append(stbl, fullBox("stsz", 0, 0, p));
    p.clear();
    u32(p, sampleCount);
    append(p, co64Entries);
    append(stbl, fullBox("co64", 0, 0, p));

    put(out, moovBox(width_, height_, stbl, trackDuration, false));
}

}  // namespace gmsl
