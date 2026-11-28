// The installer's disc reader: see install/iso.h.
#include "install/iso.h"
#include "install/sha1.h"
#include "game.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <memory>

namespace ps2x::launcher
{
    std::string utf8(const fs::path &p)
    {
        const auto text = p.u8string();
        return std::string(text.begin(), text.end());
    }

    fs::path pathFromUtf8(const std::string &text)
    {
        return fs::path(std::u8string(text.begin(), text.end()));
    }

    std::string sha1File(const fs::path &p)
    {
        std::ifstream file(p, std::ios::binary);
        if (!file)
            return "";
        Sha1 hash;
        std::unique_ptr<char[]> buffer(new char[1 << 20]);
        while (file)
        {
            file.read(buffer.get(), 1 << 20);
            if (file.gcount() > 0)
                hash.update(buffer.get(), static_cast<size_t>(file.gcount()));
        }
        return hash.hex();
    }

    namespace
    {
        constexpr uint32_t kSector = 2048;

        std::string upper(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return text;
        }

        uint32_t le32(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
                   static_cast<uint32_t>(p[3]) << 24;
        }

        struct Image
        {
            std::ifstream file;

            bool read(uint64_t offset, void *to, size_t size)
            {
                file.clear();
                file.seekg(static_cast<std::streamoff>(offset));
                file.read(static_cast<char *>(to), static_cast<std::streamsize>(size));
                return static_cast<size_t>(file.gcount()) == size;
            }
        };

        // "SLUS_213.73;1" -> "SLUS_213.73"
        std::string isoName(const uint8_t *p, size_t size)
        {
            std::string name(reinterpret_cast<const char *>(p), size);
            const size_t version = name.find(';');
            if (version != std::string::npos)
                name.resize(version);
            if (!name.empty() && name.back() == '.')
                name.pop_back();
            return upper(name);
        }

        // ISO 9660: the primary volume descriptor's tree, which is what the
        // console reads. Files of more than one extent (over 4 GB) do not
        // occur on a PlayStation 2 disc.
        // A file's or folder's name as a disc has them: one part of a path,
        // in plain characters. A name that is none (empty, "..", with a
        // separator or a drive's colon in it, or bytes that are no text)
        // would be copied to somewhere other than the folder it belongs in.
        bool plainName(const std::string &name)
        {
            if (name.empty() || name == "." || name == "..")
                return false;
            for (const unsigned char c : name)
                if (c < 0x20 || c >= 0x7F || c == '/' || c == '\\' || c == ':')
                    return false;
            return true;
        }

        bool walk(Image &image, uint32_t lba, uint32_t length, const std::string &prefix, std::vector<DiscFile> *out,
                  int depth, std::string *err)
        {
            if (depth > 16 || length > (64u << 20))
            {
                *err = "the disc image's folders are not those of an ISO 9660 image";
                return false;
            }
            std::vector<uint8_t> directory(length);
            if (!image.read(static_cast<uint64_t>(lba) * kSector, directory.data(), length))
            {
                *err = "the disc image is cut short (an incomplete copy?)";
                return false;
            }
            for (uint32_t at = 0; at < length;)
            {
                const uint8_t recordLength = directory[at];
                if (recordLength == 0)
                {
                    at = (at / kSector + 1) * kSector; // records do not span sectors
                    continue;
                }
                if (at + recordLength > length || recordLength < 34)
                    break;
                const uint8_t *record = &directory[at];
                const uint32_t extent = le32(record + 2), size = le32(record + 10);
                const uint8_t flags = record[25], nameLength = record[32];
                at += recordLength;
                if (nameLength == 1 && (record[33] == 0 || record[33] == 1))
                    continue; // . and ..
                if (33u + nameLength > recordLength)
                    break;
                if (flags & 0x80)
                {
                    *err = "the disc image has a file split over several extents, which is not supported";
                    return false;
                }
                const std::string name = isoName(record + 33, nameLength);
                if (!plainName(name))
                {
                    *err = "the disc image has a file whose name is not one a PlayStation 2 disc has";
                    return false;
                }
                const std::string path = prefix.empty() ? name : prefix + "/" + name;
                if (flags & 0x02)
                {
                    if (!walk(image, extent, size, path, out, depth + 1, err))
                        return false;
                }
                else
                {
                    DiscFile file;
                    file.path = path;
                    file.offset = static_cast<uint64_t>(extent) * kSector;
                    file.size = size;
                    out->push_back(file);
                }
            }
            return true;
        }

        bool listImage(const fs::path &p, std::vector<DiscFile> *files, std::string *err)
        {
            Image image;
            image.file.open(p, std::ios::binary);
            if (!image.file)
            {
                *err = "the disc image could not be opened";
                return false;
            }
            uint8_t descriptor[kSector];
            for (uint32_t sector = 16; sector < 64; ++sector)
            {
                if (!image.read(static_cast<uint64_t>(sector) * kSector, descriptor, kSector) ||
                    std::memcmp(descriptor + 1, "CD001", 5) != 0 || descriptor[0] == 255)
                    break;
                if (descriptor[0] != 1)
                    continue;
                const uint8_t *root = descriptor + 156;
                if (!walk(image, le32(root + 2), le32(root + 10), "", files, 0, err))
                    return false;
                // What the directory says must be in the file.
                std::error_code ec;
                const uint64_t length = fs::file_size(p, ec);
                for (const DiscFile &file : *files)
                    if (!ec && file.offset + file.size > length)
                    {
                        *err = "the disc image is cut short (an incomplete copy?): " + file.path + " runs past its end";
                        return false;
                    }
                return true;
            }
            *err = "this is not an ISO 9660 disc image (a .bin/.cue or compressed image has to be converted to .iso)";
            return false;
        }

        // The folders the runtime and the installer keep beside the disc's
        // files in an install: not part of the disc.
        bool ownFolder(const std::string &top)
        {
            return top == "MC0" || top == "MC1" || top == "SETUP.PARTIAL";
        }

        bool listFolder(const fs::path &p, std::vector<DiscFile> *files, std::string *err)
        {
            std::error_code ec;
            // A disc's folder has SYSTEM.CNF at its top. Looked for first: a
            // folder that is none (a whole drive, dropped by mistake) is
            // then not walked to its last file before it is refused.
            bool disc = false;
            for (fs::directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec;
                 it.increment(ec))
                disc = disc || upper(utf8(it->path().filename())) == "SYSTEM.CNF";
            if (!disc)
            {
                *err = "there is no SYSTEM.CNF in this folder: choose the folder that holds the disc's files";
                return false;
            }
            for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end;
                 it != end && !ec; it.increment(ec))
            {
                const std::string relative = upper(utf8(fs::relative(it->path(), p, ec)));
                std::string path = relative;
                std::replace(path.begin(), path.end(), '\\', '/');
                if (ownFolder(path.substr(0, path.find('/'))))
                {
                    if (it->is_directory(ec))
                        it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(ec))
                    continue;
                DiscFile file;
                file.path = path;
                file.source = it->path();
                file.size = static_cast<uint64_t>(it->file_size(ec));
                files->push_back(file);
            }
            if (ec)
            {
                *err = "the folder could not be read: " + ec.message();
                return false;
            }
            return true;
        }

        const DiscFile *find(const Disc &disc, const std::string &path)
        {
            const std::string wanted = upper(path);
            for (const DiscFile &file : disc.files)
                if (file.path == wanted)
                    return &file;
            return nullptr;
        }

        // SYSTEM.CNF's "BOOT2 = cdrom0:\SLUS_213.73;1" -> "SLUS_213.73"
        std::string bootName(const std::vector<uint8_t> &cnf)
        {
            const std::string text = upper(std::string(cnf.begin(), cnf.end()));
            const size_t key = text.find("BOOT2");
            if (key == std::string::npos)
                return "";
            size_t start = text.find_first_of("\r\n", key);
            const std::string line = text.substr(key, start == std::string::npos ? std::string::npos : start - key);
            start = line.find_last_of(":\\/");
            if (start == std::string::npos)
                return "";
            std::string name = line.substr(start + 1);
            name.resize(std::min(name.size(), name.find_first_of("; \t")));
            return name;
        }

        // "SLES_520.21" -> "SLES-52021"
        std::string serialOf(std::string boot)
        {
            std::replace(boot.begin(), boot.end(), '_', '-');
            boot.erase(std::remove(boot.begin(), boot.end(), '.'), boot.end());
            return boot;
        }
    }

    bool readDiscFile(const Disc &disc, const std::string &path, std::vector<uint8_t> *out)
    {
        const DiscFile *file = find(disc, path);
        if (!file || file->size > (64u << 20))
            return false;
        out->resize(static_cast<size_t>(file->size));
        std::ifstream in(disc.isImage ? disc.source : file->source, std::ios::binary);
        if (disc.isImage)
            in.seekg(static_cast<std::streamoff>(file->offset));
        in.read(reinterpret_cast<char *>(out->data()), static_cast<std::streamsize>(file->size));
        return static_cast<uint64_t>(in.gcount()) == file->size;
    }

    bool openDisc(const fs::path &source, Disc *disc, std::string *err)
    {
        std::error_code ec;
        disc->source = source;
        disc->files.clear();
        disc->total = 0;
        if (!fs::exists(source, ec))
        {
            *err = "there is no such file or folder";
            return false;
        }
        disc->isImage = fs::is_regular_file(source, ec);
        if (!(disc->isImage ? listImage(source, &disc->files, err) : listFolder(source, &disc->files, err)))
            return false;
        for (const DiscFile &file : disc->files)
            disc->total += file.size;

        std::vector<uint8_t> cnf;
        const std::string boot = readDiscFile(*disc, "SYSTEM.CNF", &cnf) ? bootName(cnf) : std::string();
        if (boot.empty())
        {
            *err = disc->isImage ? "this is not a PlayStation 2 game disc (it has no SYSTEM.CNF that boots a game)"
                                 : "there is no SYSTEM.CNF in this folder: choose the folder that holds the disc's files";
            return false;
        }
        const Game &wanted = game();
        if (boot != wanted.bootFile)
        {
            *err = "this is " + serialOf(boot) + ", not " + wanted.name + " (" + wanted.release + ") " + wanted.serial +
                   ". Only that release is supported.";
            return false;
        }
        std::vector<uint8_t> executable;
        if (!readDiscFile(*disc, wanted.bootFile, &executable))
        {
            *err = std::string("the disc's ") + wanted.bootFile + " could not be read";
            return false;
        }
        Sha1 hash;
        hash.update(executable.data(), executable.size());
        const std::string sha1 = hash.hex();
        if (sha1 != wanted.bootSha1)
        {
            *err = std::string("this disc's ") + wanted.bootFile + " is not the one this build was made from (SHA-1 " + sha1 +
                   "): another pressing, or a damaged or modified copy";
            return false;
        }
        return true;
    }

    bool copyDisc(const Disc &disc, const fs::path &dest, const std::function<bool(uint64_t, uint64_t)> &progress,
                  std::string *err)
    {
        constexpr size_t kChunk = 4u << 20;
        std::error_code ec;
        fs::create_directories(dest, ec);
        std::ifstream image;
        if (disc.isImage)
        {
            image.open(disc.source, std::ios::binary);
            if (!image)
            {
                *err = "the disc image could not be opened";
                return false;
            }
        }
        std::unique_ptr<char[]> buffer(new char[kChunk]);
        uint64_t done = 0;
        for (const DiscFile &file : disc.files)
        {
            const fs::path to = dest / pathFromUtf8(file.path);
            fs::create_directories(to.parent_path(), ec);
            std::ofstream out(to, std::ios::binary | std::ios::trunc);
            if (!out)
            {
                *err = "could not write " + utf8(to);
                return false;
            }
            std::ifstream own;
            if (disc.isImage)
            {
                image.clear();
                image.seekg(static_cast<std::streamoff>(file.offset));
            }
            else
            {
                own.open(file.source, std::ios::binary);
                if (!own)
                {
                    *err = "could not read " + utf8(file.source);
                    return false;
                }
            }
            std::istream &in = disc.isImage ? static_cast<std::istream &>(image) : static_cast<std::istream &>(own);
            for (uint64_t left = file.size; left != 0;)
            {
                const size_t size = static_cast<size_t>(std::min<uint64_t>(left, kChunk));
                in.read(buffer.get(), static_cast<std::streamsize>(size));
                if (static_cast<size_t>(in.gcount()) != size)
                {
                    *err = "a read failed in " + file.path + (disc.isImage ? " (the disc image is cut short?)" : "");
                    return false;
                }
                out.write(buffer.get(), static_cast<std::streamsize>(size));
                if (!out)
                {
                    *err = "a write failed for " + utf8(to) + " (is the drive full?)";
                    return false;
                }
                left -= size;
                done += size;
                if (!progress(done, disc.total))
                {
                    *err = "cancelled";
                    return false;
                }
            }
            out.close();
            if (!out)
            {
                *err = "a write failed for " + utf8(to) + " (is the drive full?)";
                return false;
            }
        }
        return true;
    }
}
