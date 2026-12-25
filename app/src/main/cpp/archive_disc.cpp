#include "archive_disc.h"
#include <archive.h>
#include <archive_entry.h>
#include <android/log.h>
#include <unistd.h>
#include <sys/stat.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace emucorer::archive_disc {
namespace {
constexpr const char* kPrefix = "archive://";
constexpr size_t kMaxEntries = 5000;
constexpr int64_t kBlockSize = 1024 * 1024;
constexpr size_t kMaxBlocks = 32;
// A reader can only go forwards. A game that reads from two places in turns gets one for each, as going back means to
// decompress all from the start. In a solid archive a reader keeps up to 64 MB of what it has read, in a ZIP 32 KB.
constexpr size_t kMaxReaders = 2;
constexpr size_t kMaxZipReaders = 4;
struct MountState {
    int fd = -1;
    std::map<std::string, int64_t> entries;
    // Without an archive: the open file of each entry.
    std::map<std::string, int> files;
    struct Block { std::vector<uint8_t> data; uint64_t used; };
    std::map<std::pair<std::string, int64_t>, Block> blocks;
    std::mutex cache_mutex;
    uint64_t cache_clock = 0;
    ~MountState() {
        if (fd >= 0) close(fd);
        for (const auto& file : files) close(file.second);
    }
};
struct Source { std::shared_ptr<MountState> mount; int64_t offset = 0; std::array<char, 65536> buffer{}; };
struct Reader {
    Source source;
    int64_t decoded = 0;
    uint64_t used = 0;
    struct archive* archive = nullptr;
    ~Reader() { if (archive) archive_read_free(archive); }
};
struct FileHandle {
    std::shared_ptr<MountState> mount;
    std::string path, entry;
    int fd = -1;
    int64_t position = 0, size = 0;
    std::vector<std::unique_ptr<Reader>> readers;
    uint64_t clock = 0;
};
std::mutex g_mutex;
std::map<std::string, std::shared_ptr<MountState>> g_mounts;
std::atomic<uint64_t> g_next{1};

la_ssize_t ReadSource(struct archive*, void* data, const void** output) {
    auto* s = static_cast<Source*>(data);
    const ssize_t count = pread(s->mount->fd, s->buffer.data(), s->buffer.size(), s->offset);
    if (count < 0) return -1;
    s->offset += count; *output = s->buffer.data(); return count;
}
la_int64_t SkipSource(struct archive*, void* data, la_int64_t count) {
    auto* s = static_cast<Source*>(data);
    if (count < 0) return 0;
    struct stat st{};
    if (fstat(s->mount->fd, &st) != 0) return 0;
    const int64_t n = std::min<int64_t>(count, std::max<int64_t>(0, st.st_size - s->offset));
    s->offset += n; return n;
}
la_int64_t SeekSource(struct archive*, void* data, la_int64_t offset, int whence) {
    auto* s = static_cast<Source*>(data); struct stat st{};
    if (fstat(s->mount->fd, &st) != 0) return -1;
    const int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? s->offset : whence == SEEK_END ? st.st_size : -1;
    if (base < 0 || offset < -base || (offset > 0 && base > INT64_MAX - offset)) return -1;
    s->offset = base + offset; return s->offset;
}
int OpenSource(struct archive*, void*) { return ARCHIVE_OK; }
int CloseSource(struct archive*, void*) { return ARCHIVE_OK; }
std::unique_ptr<Reader> NewReader(const std::shared_ptr<MountState>& mount) {
    auto r = std::make_unique<Reader>(); r->source.mount = mount;
    r->archive = archive_read_new(); if (!r->archive) return {};
    archive_read_support_format_zip(r->archive);
    archive_read_support_format_7zip(r->archive);
    archive_read_support_format_rar(r->archive);
    archive_read_support_format_rar5(r->archive);
    archive_read_set_seek_callback(r->archive, SeekSource);
    if (archive_read_open2(r->archive, &r->source, OpenSource, ReadSource, SkipSource, CloseSource) != ARCHIVE_OK) return {};
    return r;
}
std::string Normalize(const char* name) {
    if (!name) return {};
    std::string value(name); std::replace(value.begin(), value.end(), '\\', '/');
    while (value.rfind("./", 0) == 0) value.erase(0, 2);
    if (value.empty() || value[0] == '/' || value.find("://") != std::string::npos) return {};
    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find('/', start);
        const auto part = value.substr(start, end == std::string::npos ? end : end - start);
        if (part == ".." || part.empty()) return {};
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return value;
}
std::string Lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
std::string Extension(const std::string& s) { auto p = s.find_last_of('.'); return p == std::string::npos ? "" : Lower(s.substr(p)); }
const char* EntryName(struct archive_entry* entry) {
    const char* name = archive_entry_pathname_utf8(entry);
    return name ? name : archive_entry_pathname(entry);
}
// A warning is about the date or the checksum in one of two headers, for example: the entry can be read.
int NextEntry(struct archive* archive, struct archive_entry** entry) {
    const int status = archive_read_next_header(archive, entry);
    return status == ARCHIVE_WARN ? ARCHIVE_OK : status;
}
Reader* NewEntryReader(const FileHandle& file, std::unique_ptr<Reader>& reader) {
    reader = NewReader(file.mount);
    if (!reader) return nullptr;
    struct archive_entry* entry = nullptr;
    while (NextEntry(reader->archive, &entry) == ARCHIVE_OK) {
        if (Normalize(EntryName(entry)) == file.entry) return reader.get();
    }
    return nullptr;
}
// The reader with the least to go through on the way to [start].
Reader* FindReader(FileHandle& file, int64_t start) {
    Reader* best = nullptr;
    for (const auto& reader : file.readers) {
        if (reader->decoded <= start && (!best || reader->decoded > best->decoded)) best = reader.get();
    }
    if (!best) {
        const bool zip = !file.readers.empty() &&
            (archive_format(file.readers[0]->archive) & ARCHIVE_FORMAT_BASE_MASK) == ARCHIVE_FORMAT_ZIP;
        if (file.readers.size() >= (zip ? kMaxZipReaders : kMaxReaders)) {
            file.readers.erase(std::min_element(file.readers.begin(), file.readers.end(),
                [](const auto& a, const auto& b) { return a->used < b->used; }));
        }
        std::unique_ptr<Reader> reader;
        best = NewEntryReader(file, reader);
        if (!best) return nullptr;
        file.readers.push_back(std::move(reader));
    }
    best->used = ++file.clock;
    return best;
}
bool ReadData(Reader& reader, uint8_t* data, size_t size) {
    while (size > 0) {
        const la_ssize_t n = archive_read_data(reader.archive, data, size);
        if (n <= 0) return false;
        data += n; size -= static_cast<size_t>(n); reader.decoded += n;
    }
    return true;
}
bool DecodeBlock(FileHandle& file, int64_t start, std::vector<uint8_t>& data) {
    Reader* const reader = FindReader(file, start);
    if (!reader) {
        __android_log_print(ANDROID_LOG_ERROR, "EmuCoreR-Archive", "cannot open entry %s", file.entry.c_str());
        return false;
    }
    std::array<uint8_t, 65536> discard;
    bool ok = true;
    while (ok && reader->decoded < start)
        ok = ReadData(*reader, discard.data(), static_cast<size_t>(std::min<int64_t>(discard.size(), start - reader->decoded)));
    data.resize(static_cast<size_t>(std::min<int64_t>(kBlockSize, file.size - start)));
    if (ok && ReadData(*reader, data.data(), data.size())) return true;
    const char* const error = archive_error_string(reader->archive);
    __android_log_print(ANDROID_LOG_ERROR, "EmuCoreR-Archive", "read %s offset=%lld error=%s", file.entry.c_str(),
        static_cast<long long>(reader->decoded), error ? error : "none");
    // It is somewhere in the middle of an error, the next read starts anew.
    file.readers.erase(std::find_if(file.readers.begin(), file.readers.end(),
        [reader](const auto& r) { return r.get() == reader; }));
    return false;
}
bool Resolve(const std::string& path, std::shared_ptr<MountState>& mount, std::string& entry) {
    if (path.rfind(kPrefix, 0) != 0) return false;
    const size_t begin = std::strlen(kPrefix), slash = path.find('/', begin);
    if (slash == std::string::npos) return false;
    const std::string id = path.substr(begin, slash - begin);
    entry = Normalize(path.c_str() + slash + 1); if (entry.empty()) return false;
    std::lock_guard lock(g_mutex);
    auto it = g_mounts.find(id); if (it == g_mounts.end()) return false;
    mount = it->second; return mount->entries.count(entry) != 0;
}
const char* GetPath(ecr_vfs_file_handle* h) { return reinterpret_cast<FileHandle*>(h)->path.c_str(); }
ecr_vfs_file_handle* Open(const char* path, unsigned mode, unsigned) {
    if (!path || mode != ECR_VFS_FILE_ACCESS_READ) return nullptr;
    std::shared_ptr<MountState> mount; std::string entry;
    if (!Resolve(path, mount, entry)) return nullptr;
    auto f = std::make_unique<FileHandle>(); f->mount = mount; f->path = path; f->entry = entry; f->size = mount->entries.at(entry);
    if (const auto file = mount->files.find(entry); file != mount->files.end()) f->fd = file->second;
    return reinterpret_cast<ecr_vfs_file_handle*>(f.release());
}
int Close(ecr_vfs_file_handle* h) { delete reinterpret_cast<FileHandle*>(h); return 0; }
int64_t Size(ecr_vfs_file_handle* h) { return reinterpret_cast<FileHandle*>(h)->size; }
int64_t Tell(ecr_vfs_file_handle* h) { return reinterpret_cast<FileHandle*>(h)->position; }
int64_t Seek(ecr_vfs_file_handle* h, int64_t offset, int origin) {
    auto& f = *reinterpret_cast<FileHandle*>(h);
    int64_t base = origin == ECR_VFS_SEEK_POSITION_START ? 0 : origin == ECR_VFS_SEEK_POSITION_CURRENT ? f.position : origin == ECR_VFS_SEEK_POSITION_END ? f.size : -1;
    if (base < 0 || offset < -base || (offset > 0 && base > INT64_MAX - offset)) return -1;
    f.position = base + offset; return f.position;
}
int64_t Read(ecr_vfs_file_handle* h, void* output, uint64_t length) {
    auto& f = *reinterpret_cast<FileHandle*>(h);
    if (f.position >= f.size) return 0;
    const uint64_t wanted = std::min<uint64_t>(length, f.size - f.position);
    auto* dest = static_cast<uint8_t*>(output);
    uint64_t copied = 0;
    if (f.fd >= 0) {
        while (copied < wanted) {
            const ssize_t n = pread(f.fd, dest + copied, wanted - copied, f.position);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && copied == 0) return -1;
            if (n <= 0) break;
            copied += static_cast<uint64_t>(n); f.position += n;
        }
        return static_cast<int64_t>(copied);
    }
    // Keep a bounded, shared cache of decompressed blocks in memory only.
    // A seek never materializes a complete image on storage.
    std::lock_guard lock(f.mount->cache_mutex);
    while (copied < wanted) {
        const int64_t block = f.position / kBlockSize;
        const int64_t block_start = block * kBlockSize;
        const auto key = std::make_pair(f.entry, block);
        auto it = f.mount->blocks.find(key);
        if (it == f.mount->blocks.end()) {
            MountState::Block decoded;
            if (!DecodeBlock(f, block_start, decoded.data)) return copied ? static_cast<int64_t>(copied) : -1;
            decoded.used = ++f.mount->cache_clock;
            if (f.mount->blocks.size() >= kMaxBlocks) {
                auto oldest = std::min_element(f.mount->blocks.begin(), f.mount->blocks.end(),
                    [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
                f.mount->blocks.erase(oldest);
            }
            it = f.mount->blocks.emplace(key, std::move(decoded)).first;
        }
        it->second.used = ++f.mount->cache_clock;
        const size_t in_block = static_cast<size_t>(f.position - block_start);
        const size_t n = static_cast<size_t>(std::min<uint64_t>(wanted - copied, it->second.data.size() - in_block));
        if (!n) break;
        std::memcpy(dest + copied, it->second.data.data() + in_block, n);
        copied += n; f.position += n;
    }
    return static_cast<int64_t>(copied);
}
int64_t Write(ecr_vfs_file_handle*, const void*, uint64_t) { return -1; }
int Flush(ecr_vfs_file_handle*) { return 0; }
int Remove(const char*) { return -1; }
int Rename(const char*, const char*) { return -1; }
int Stat(const char* path, int32_t* size) {
    std::shared_ptr<MountState> mount; std::string entry;
    if (!path || !Resolve(path, mount, entry)) return 0;
    if (size) *size = static_cast<int32_t>(std::min<int64_t>(mount->entries.at(entry), INT32_MAX));
    return ECR_VFS_STAT_IS_VALID;
}
ecr_vfs_interface g_interface = {GetPath, Open, Close, Size, Tell, Seek, Read, Write, Flush, Remove, Rename,
                                  nullptr, Stat, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
}
std::string Mount(int fd) {
    auto mount = std::make_shared<MountState>(); mount->fd = dup(fd);
    if (mount->fd < 0) return {};
    auto reader = NewReader(mount); if (!reader) return {};
    std::vector<std::string> cues, images;
    struct archive_entry* e = nullptr;
    int status = ARCHIVE_OK; size_t count = 0;
    while ((status = NextEntry(reader->archive, &e)) == ARCHIVE_OK) {
        if (++count > kMaxEntries || archive_entry_is_encrypted(e) > 0) return {};
        if (archive_entry_filetype(e) != AE_IFREG) continue;
        const std::string name = Normalize(EntryName(e)); const int64_t size = archive_entry_size(e);
        if (name.empty() || size < 0 || !mount->entries.emplace(name, size).second) return {};
        const std::string ext = Extension(name);
        if (ext == ".cue") cues.push_back(name);
        else if (ext == ".bin" || ext == ".iso" || ext == ".img") images.push_back(name);
    }
    if (status != ARCHIVE_EOF) return {};
    const std::string selected = cues.size() == 1 ? cues[0] : cues.empty() && images.size() == 1 ? images[0] : "";
    if (selected.empty()) return {};
    const std::string id = std::to_string(g_next.fetch_add(1));
    { std::lock_guard lock(g_mutex); g_mounts[id] = mount; }
    return std::string(kPrefix) + id + "/" + selected;
}
std::string MountFiles(const std::vector<std::pair<std::string, int>>& files) {
    if (files.empty()) return {};
    auto mount = std::make_shared<MountState>();
    for (const auto& [file_name, fd] : files) {
        const std::string name = Normalize(file_name.c_str());
        struct stat st{};
        if (name.empty() || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return {};
        if (!mount->entries.emplace(name, st.st_size).second) continue;
        const int copy = dup(fd);
        if (copy < 0) return {};
        mount->files.emplace(name, copy);
        // Asked for once here, so that a file the system doesn't let read is known before the game starts.
        char first;
        if (pread(copy, &first, 1, 0) != 1) return {};
    }
    const std::string id = std::to_string(g_next.fetch_add(1));
    { std::lock_guard lock(g_mutex); g_mounts[id] = mount; }
    return std::string(kPrefix) + id + "/" + Normalize(files[0].first.c_str());
}
void Unmount(const std::string& path) {
    if (path.rfind(kPrefix, 0) != 0) return;
    const auto begin = std::strlen(kPrefix), slash = path.find('/', begin);
    if (slash == std::string::npos) return;
    std::lock_guard lock(g_mutex); g_mounts.erase(path.substr(begin, slash - begin));
}
const ecr_vfs_interface* Interface() { return &g_interface; }
}
