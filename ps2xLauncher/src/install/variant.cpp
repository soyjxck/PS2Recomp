// The variants of the game's disc (Game::discVariants) and the patches that
// make them: see install/install.h. A patch is applied to the release's
// image, and of the image it makes only the variant's own files are written:
// they are found by the image's folders as its first bytes come, and each is
// checked, by its size and its SHA-1, and so is the executable, which must
// be the release's. The image itself is never written.
#include "install/install.h"
#include "install/sha1.h"
#include "install/vcdiff.h"
#include "game.h"
#include "runtime/ps2_lang.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>

namespace ps2x::launcher
{
    namespace
    {
        std::string upper(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return text;
        }

        std::string number(uint64_t value)
        {
            char text[32];
            std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(value));
            return text;
        }

        // What a patch applied to the release's image is written to: the
        // variant's files, into `folder`, as their bytes come, the image's
        // other bytes passed over once its folders are known. The bytes
        // before that point are kept, for a patch that copies from what it
        // has made (VCD_TARGET), and so are the files' (read back from them).
        class VariantFiles : public vcdiff::Target
        {
        public:
            VariantFiles(const fs::path &folder, const DiscVariant &variant) : folder(folder), variant(variant) {}

            bool write(const uint8_t *data, size_t size, std::string *err) override
            {
                if (listed)
                    return route(data, size, at, err) && (at += size, true);
                head.insert(head.end(), data, data + size);
                at += size;
                std::vector<DiscFile> files;
                std::string why;
                bool more = false;
                const auto read = [&](uint64_t offset, void *to, size_t bytes)
                {
                    if (offset > head.size() || bytes > head.size() - offset)
                    {
                        more = true;
                        return false;
                    }
                    std::memcpy(to, head.data() + offset, bytes);
                    return true;
                };
                if (!listIso(read, &files, &why))
                {
                    if (!more)
                    {
                        *err = trf("what the patch makes is not a disc image: {1}", why);
                        return false;
                    }
                    if (head.size() > (64u << 20))
                    {
                        *err = tr("what the patch makes has its folders where the setup does not look for them: "
                                  "apply the patch with xdelta3 and add the image it makes");
                        return false;
                    }
                    return true; // its folders are further on
                }
                return open(files, err) && route(head.data(), head.size(), 0, err);
            }

            bool read(uint64_t offset, uint8_t *to, size_t size) override
            {
                if (offset <= head.size() && size <= head.size() - offset)
                {
                    std::memcpy(to, head.data() + offset, size);
                    return true;
                }
                for (Output &output : outputs)
                    if (output.out && offset >= output.offset && offset + size <= output.offset + output.done)
                    {
                        output.out->flush();
                        std::ifstream back(output.path, std::ios::binary);
                        back.seekg(static_cast<std::streamoff>(offset - output.offset));
                        back.read(reinterpret_cast<char *>(to), static_cast<std::streamsize>(size));
                        return static_cast<size_t>(back.gcount()) == size;
                    }
                return false;
            }

            // Every file whole, with the size and the SHA-1 it is to have.
            bool finish(std::string *err)
            {
                if (!listed)
                {
                    *err = tr("what the patch makes is not a disc image");
                    return false;
                }
                for (Output &output : outputs)
                {
                    if (output.out)
                    {
                        output.out->close();
                        if (!*output.out)
                        {
                            *err = trf("a write failed for {1} (is the drive full?)", utf8(output.path));
                            return false;
                        }
                    }
                    const std::string sha1 = output.hash.hex();
                    if (output.done != output.size || (!output.sha1.empty() && sha1 != output.sha1))
                    {
                        *err = trf("the patch made a {1} that is not {2}'s (SHA-1 {3}): the patch or the image it was "
                                   "applied to is not the one it is to be",
                                   output.name, tr(variant.name), sha1);
                        return false;
                    }
                }
                return true;
            }

        private:
            struct Output
            {
                std::string name;      // as the disc names it
                fs::path path;         // where it goes; empty for the executable, which is only checked
                uint64_t offset = 0, size = 0, done = 0;
                std::string sha1;      // what it is to have
                Sha1 hash;
                std::unique_ptr<std::ofstream> out;
            };

            // The image's folders are known: the files to write, where they are.
            bool open(const std::vector<DiscFile> &files, std::string *err)
            {
                listed = true;
                const auto find = [&](const std::string &path) -> const DiscFile *
                {
                    for (const DiscFile &file : files)
                        if (file.path == upper(path))
                            return &file;
                    return nullptr;
                };
                for (const VariantFile &wanted : variant.files)
                {
                    const DiscFile *file = find(wanted.path);
                    if (!file || file->size != wanted.size)
                    {
                        *err = trf("what the patch makes is not {1}: its {2} is not there, or not at its size",
                                   tr(variant.name), wanted.path);
                        return false;
                    }
                    Output output;
                    output.name = file->path;
                    output.path = folder / pathFromUtf8(file->path);
                    output.offset = file->offset;
                    output.size = file->size;
                    output.sha1 = wanted.sha1;
                    std::error_code ec;
                    fs::create_directories(output.path.parent_path(), ec);
                    output.out = std::make_unique<std::ofstream>(output.path, std::ios::binary | std::ios::trunc);
                    if (!*output.out)
                    {
                        *err = trf("could not write {1}", utf8(output.path));
                        return false;
                    }
                    outputs.push_back(std::move(output));
                }
                const DiscFile *boot = find(game().bootFile);
                if (!boot)
                {
                    *err = trf("what the patch makes has no {1}", game().bootFile);
                    return false;
                }
                Output check;
                check.name = boot->path;
                check.offset = boot->offset;
                check.size = boot->size;
                check.sha1 = *variant.bootSha1 ? variant.bootSha1 : game().bootSha1;
                outputs.push_back(std::move(check));
                return true;
            }

            // The bytes of the image at `offset` to those files they are of.
            bool route(const uint8_t *data, size_t size, uint64_t offset, std::string *err)
            {
                const uint64_t end = offset + size;
                for (Output &output : outputs)
                {
                    const uint64_t from = std::max(offset, output.offset + output.done);
                    const uint64_t to = std::min(end, output.offset + output.size);
                    if (from >= to)
                        continue;
                    const uint8_t *bytes = data + (from - offset);
                    const size_t count = static_cast<size_t>(to - from);
                    if (from != output.offset + output.done)
                    {
                        *err = tr("the patch's result came out of order");
                        return false;
                    }
                    output.hash.update(bytes, count);
                    if (output.out)
                    {
                        output.out->write(reinterpret_cast<const char *>(bytes), static_cast<std::streamsize>(count));
                        if (!*output.out)
                        {
                            *err = trf("a write failed for {1} (is the drive full?)", utf8(output.path));
                            return false;
                        }
                    }
                    output.done += count;
                }
                return true;
            }

            const fs::path folder;
            const DiscVariant &variant;
            std::vector<uint8_t> head; // the bytes up to where the folders were known
            bool listed = false;
            uint64_t at = 0;
            std::vector<Output> outputs;
        };
    }

    std::string variantName(int variant)
    {
        const Game &g = game();
        if (variant >= 0 && variant < static_cast<int>(g.discVariants.size()))
            // TRANSLATORS: A version of the game's disc the community made: "the undub v1.0a (Japanese voices)".
            return trf("the {1}", tr(g.discVariants[static_cast<size_t>(variant)].name));
        // TRANSLATORS: The game's disc as it was released: "the US release".
        return trf("the {1} release", g.release);
    }

    bool needsPatch(const Source &source, const Patch &patch, std::string *why)
    {
        const Game &g = game();
        if (g.releaseAlone || patch.set() || !source.set() || source.variant >= 0)
            return false;
        // Named after the variant the build was made from, where there is one.
        int named = -1;
        for (size_t v = 0; v < g.discVariants.size(); ++v)
            if (named < 0 && *g.discVariants[v].patch.name)
                named = static_cast<int>(v);
        for (size_t v = 0; v < g.discVariants.size(); ++v)
            if (*g.discVariants[v].bootSha1 && *g.discVariants[v].patch.name)
                named = static_cast<int>(v);
        if (why && named >= 0)
            // TRANSLATORS: The disc added is the release, and the port is made for a version of it the community made,
            // which a patch makes: "This port is made for the English translation v1.1: add its patch, Lost Kefin
            // English V1.1.xdelta, or the image it makes in the place of the disc."
            *why = trf("This port is made for {1}: add its patch, {2}, or the image it makes in the place of the disc.",
                       variantName(named), g.discVariants[static_cast<size_t>(named)].patch.name);
        return true;
    }

    uint64_t variantBytes(int variant)
    {
        uint64_t bytes = 0;
        if (variant >= 0 && variant < static_cast<int>(game().discVariants.size()))
            for (const VariantFile &file : game().discVariants[static_cast<size_t>(variant)].files)
                bytes += file.size;
        return bytes;
    }

    bool looksLikePatch(const fs::path &p)
    {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec))
            return false;
        std::ifstream in(p, std::ios::binary);
        uint8_t magic[4] = {};
        in.read(reinterpret_cast<char *>(magic), sizeof(magic));
        return in.gcount() == 4 && magic[0] == 0xD6 && magic[1] == 0xC3 && magic[2] == 0xC4;
    }

    bool identifyPatch(const fs::path &p, Patch *patch, std::string *err)
    {
        *patch = Patch();
        vcdiff::Header header;
        if (!vcdiff::readHeader(p, &header, err))
            return false;
        std::error_code ec;
        const uint64_t size = static_cast<uint64_t>(fs::file_size(p, ec));
        std::ifstream in(p, std::ios::binary);
        std::vector<char> first(1u << 20);
        in.read(first.data(), static_cast<std::streamsize>(first.size()));
        Sha1 hash;
        hash.update(first.data(), static_cast<size_t>(in.gcount()));
        const std::string head = hash.hex();
        const Game &g = game();
        std::string known;
        for (size_t v = 0; v < g.discVariants.size(); ++v)
        {
            const VariantPatch &wanted = g.discVariants[v].patch;
            if (!*wanted.name)
                continue;
            if (size == wanted.size && head == wanted.headSha1)
            {
                patch->path = p;
                patch->variant = static_cast<int>(v);
                return true;
            }
            known += known.empty() ? std::string(wanted.name) : std::string(", ") + wanted.name;
        }
        *err = known.empty() ? trf("this is a patch, and {1} takes none", gameName())
                             : trf("this is a patch, but not one {1} knows: it takes {2}", gameName(), known);
        return false;
    }

    bool patchBeside(const fs::path &image, Patch *patch)
    {
        std::error_code ec;
        const fs::path folder = image.parent_path().empty() ? fs::path(".") : image.parent_path();
        for (const DiscVariant &variant : game().discVariants)
        {
            if (!*variant.patch.name)
                continue;
            for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
                 it != end && !ec; it.increment(ec))
            {
                std::error_code sized;
                if (!it->is_regular_file(sized) || it->file_size(sized) != variant.patch.size)
                    continue;
                std::string err;
                if (identifyPatch(it->path(), patch, &err))
                    return true;
            }
        }
        *patch = Patch();
        return false;
    }

    bool patchApplies(const Source &source, const Patch &patch, std::string *err)
    {
        const Game &g = game();
        if (!patch.set() || patch.variant >= static_cast<int>(g.discVariants.size()))
            return false;
        const VariantPatch &wanted = g.discVariants[static_cast<size_t>(patch.variant)].patch;
        if (source.variant >= 0)
        {
            *err = trf("the disc added is {1} already: the patch is not needed", variantName(source.variant));
            return false;
        }
        if (!source.image)
        {
            *err = trf("the patch is applied to the {1} disc's image, the .iso it was made for, not to a folder: add the "
                       ".iso",
                       g.release);
            return false;
        }
        std::error_code ec;
        const uint64_t size = static_cast<uint64_t>(fs::file_size(source.path, ec));
        if (wanted.imageSize != 0 && size != wanted.imageSize)
        {
            *err = trf("the patch applies to the Redump image of the {1} disc ({2} bytes, MD5 {3}), and this image is "
                       "another copy of it ({4} bytes): use one that is that image",
                       g.release, number(wanted.imageSize), wanted.imageMd5, number(size));
            return false;
        }
        return true;
    }

    bool applyPatch(const fs::path &image, const Patch &patch, const fs::path &folder,
                    const std::function<bool(uint64_t, uint64_t)> &progress, std::string *err)
    {
        vcdiff::FileSource source;
        if (!source.open(image))
        {
            *err = tr("the disc image could not be opened");
            return false;
        }
        VariantFiles files(folder, game().discVariants[static_cast<size_t>(patch.variant)]);
        return vcdiff::apply(patch.path, source, files, progress, err) && files.finish(err);
    }
}
