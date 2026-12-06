#include "ps2recomp/sce_symbol_scanner.h"
#include "ps2recomp/sce_symbol_database_data.h"
#include "ps2recomp/types.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace fs = std::filesystem;

namespace ps2recomp
{
    namespace
    {
        enum class RelocationType
        {
            None,
            Mips26,
            MipsLo16,
            MipsHi16,
            Mips32,
            MipsGpRel16,
            MipsLiteral,
        };

        struct MatchSymbolKey
        {
            std::string library;
            std::string name;
            std::string hash;
            uint32_t variantHash = 0;
        };

        struct RelocationRecord
        {
            uint32_t offset = 0;
            RelocationType type = RelocationType::None;
            std::string symbol; // what a MIPS_26 relocation calls, by name ("" or "<data>" for none)
        };

        struct SymbolRecord
        {
            std::string library;
            std::string name;
            std::string hashText;
            std::array<uint8_t, 20> hash = {};
            uint32_t variantHash = 0;
            uint32_t size = 0;
            bool isFunction = false;
            std::vector<RelocationRecord> relocations;
            std::vector<std::string> sdk; // the SDK versions this variant is in

            size_t staticBitCount() const
            {
                size_t relocatedStaticBits = 0;
                for (const auto &relocation : relocations)
                {
                    switch (relocation.type)
                    {
                    case RelocationType::None:
                        relocatedStaticBits += 32;
                        break;
                    case RelocationType::Mips26:
                        relocatedStaticBits += 6;
                        break;
                    case RelocationType::MipsLo16:
                    case RelocationType::MipsHi16:
                    case RelocationType::MipsGpRel16:
                    case RelocationType::MipsLiteral:
                        relocatedStaticBits += 16;
                        break;
                    case RelocationType::Mips32:
                        break;
                    }
                }

                const size_t totalBits = static_cast<size_t>(size) * 8;
                if (relocatedStaticBits >= totalBits)
                {
                    return 0;
                }
                return totalBits - relocatedStaticBits;
            }
        };

        struct MatchNode;

        struct MatchEdge
        {
            uint32_t value = 0;
            RelocationType relocationType = RelocationType::None;
            std::unique_ptr<MatchNode> child;
        };

        struct MatchNode
        {
            uint32_t offset = 0;
            std::vector<MatchEdge> next;
            std::vector<MatchSymbolKey> symbols;
        };

        struct Candidate
        {
            const SymbolRecord *symbol = nullptr;
            uint32_t address = 0;
            uint32_t actualSize = 0;
            // The functions it calls where the record names them: (name, address in the image).
            std::vector<std::pair<std::string, uint32_t>> calls;
        };

        // Library functions too short for the database to tell apart, or not in
        // it at all, found by their exact instructions next to functions of
        // their library that were matched: three games of the fork needed the
        // same ones bound by hand (libmpeg's accessors read the decoder's own
        // state, which the runtime's sceMpegCreate never makes).
        struct ShortRule
        {
            const char *name;
            const char *library;
            std::array<uint32_t, 8> words;
            size_t count;
            int callWord;       // the word that is a jal to `callee`, or -1
            const char *callee; // a matched function's name
            const char *before; // a matched function that starts right after it, or nullptr
        };

        static constexpr ShortRule kShortRules[] = {
            {"sceMpegIsEnd", "libmpeg", {0x8C830040u, 0x03E00008u, 0x8C620000u}, 3, -1, nullptr, nullptr},
            {"sceMpegIsRefBuffEmpty", "libmpeg", {0x8C830040u, 0x8C620004u, 0x03E00008u, 0x2C420001u}, 4, -1,
             nullptr, nullptr},
            {"sceMpegDelete", "libmpeg", {0x03E00008u, 0x24020001u}, 2, -1, nullptr, "sceMpegAddBs"},
            {"sceCdSearchFile", "libcdvd",
             {0x27BDFFF0u, 0xFFBF0000u, 0x0C000000u, 0x0000302Du, 0xDFBF0000u, 0x03E00008u, 0x27BD0010u}, 7, 2,
             "sceCdLayerSearchFile", nullptr},
        };

        static std::string toUpperAscii(std::string value)
        {
            for (char &ch : value)
            {
                ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            }
            return value;
        }

        static RelocationType parseRelocationType(const std::string &value)
        {
            const std::string upper = toUpperAscii(value);
            if (upper == "NONE")
            {
                return RelocationType::None;
            }
            if (upper == "MIPS_26" || upper == "MIPS26")
            {
                return RelocationType::Mips26;
            }
            if (upper == "LO16" || upper == "MIPS_LO16" || upper == "MIPSLO16")
            {
                return RelocationType::MipsLo16;
            }
            if (upper == "HI16" || upper == "MIPS_HI16" || upper == "MIPSHI16")
            {
                return RelocationType::MipsHi16;
            }
            if (upper == "MIPS_32" || upper == "MIPS32")
            {
                return RelocationType::Mips32;
            }
            if (upper == "MIPS_GPREL16" || upper == "MIPSGPREL16")
            {
                return RelocationType::MipsGpRel16;
            }
            if (upper == "MIPS_LITERAL" || upper == "MIPSLITERAL")
            {
                return RelocationType::MipsLiteral;
            }
            return RelocationType::None;
        }

        static uint32_t relocationMask(RelocationType type)
        {
            switch (type)
            {
            case RelocationType::None:
                return 0xFFFFFFFFu;
            case RelocationType::Mips26:
                return 0xFC000000u;
            case RelocationType::MipsLo16:
            case RelocationType::MipsHi16:
            case RelocationType::MipsGpRel16:
            case RelocationType::MipsLiteral:
                return 0xFFFF0000u;
            case RelocationType::Mips32:
                return 0u;
            }
            return 0xFFFFFFFFu;
        }

        static uint32_t readLe32(const uint8_t *data)
        {
            return static_cast<uint32_t>(data[0]) |
                   (static_cast<uint32_t>(data[1]) << 8) |
                   (static_cast<uint32_t>(data[2]) << 16) |
                   (static_cast<uint32_t>(data[3]) << 24);
        }

        static void writeLe32(uint8_t *data, uint32_t value)
        {
            data[0] = static_cast<uint8_t>(value & 0xFFu);
            data[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
            data[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
            data[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
        }

        static uint32_t disabledRelocationValue(RelocationType type, uint32_t value)
        {
            switch (type)
            {
            case RelocationType::None:
                return value;
            case RelocationType::Mips26:
                return value & 0xFC000000u;
            case RelocationType::MipsLo16:
            case RelocationType::MipsHi16:
            case RelocationType::MipsGpRel16:
            case RelocationType::MipsLiteral:
                return value & 0xFFFF0000u;
            case RelocationType::Mips32:
                return 0u;
            }
            return value;
        }

        static std::string toHex8(uint32_t value)
        {
            std::ostringstream stream;
            stream << std::hex;
            stream.width(8);
            stream.fill('0');
            stream << value;
            return stream.str();
        }

        static std::string makeSymbolKey(const std::string &library,
                                         const std::string &name,
                                         const std::string &hash,
                                         uint32_t variantHash)
        {
            return library + '\n' + name + '\n' + hash + '\n' + toHex8(variantHash);
        }

        static std::string makeSymbolKey(const SymbolRecord &symbol)
        {
            return makeSymbolKey(symbol.library, symbol.name, symbol.hashText, symbol.variantHash);
        }

        static uint8_t hexNibble(char ch)
        {
            if (ch >= '0' && ch <= '9')
            {
                return static_cast<uint8_t>(ch - '0');
            }
            if (ch >= 'a' && ch <= 'f')
            {
                return static_cast<uint8_t>(10 + ch - 'a');
            }
            if (ch >= 'A' && ch <= 'F')
            {
                return static_cast<uint8_t>(10 + ch - 'A');
            }
            throw std::runtime_error("invalid hex digit");
        }

        static std::array<uint8_t, 20> parseSha1(const std::string &hex)
        {
            if (hex.size() != 40)
            {
                throw std::runtime_error("invalid SHA-1 length");
            }

            std::array<uint8_t, 20> bytes = {};
            for (size_t i = 0; i < bytes.size(); ++i)
            {
                bytes[i] = static_cast<uint8_t>((hexNibble(hex[i * 2]) << 4) |
                                                hexNibble(hex[i * 2 + 1]));
            }
            return bytes;
        }

        static uint32_t rotateLeft(uint32_t value, uint32_t bits)
        {
            return (value << bits) | (value >> (32 - bits));
        }

        static std::array<uint8_t, 20> sha1(const std::vector<uint8_t> &data)
        {
            std::vector<uint8_t> message = data;
            const uint64_t bitLength = static_cast<uint64_t>(message.size()) * 8u;

            message.push_back(0x80u);
            while ((message.size() % 64) != 56)
            {
                message.push_back(0u);
            }

            for (int shift = 56; shift >= 0; shift -= 8)
            {
                message.push_back(static_cast<uint8_t>((bitLength >> shift) & 0xFFu));
            }

            uint32_t h0 = 0x67452301u;
            uint32_t h1 = 0xEFCDAB89u;
            uint32_t h2 = 0x98BADCFEu;
            uint32_t h3 = 0x10325476u;
            uint32_t h4 = 0xC3D2E1F0u;

            for (size_t chunk = 0; chunk < message.size(); chunk += 64)
            {
                std::array<uint32_t, 80> w = {};
                for (size_t i = 0; i < 16; ++i)
                {
                    const size_t base = chunk + i * 4;
                    w[i] = (static_cast<uint32_t>(message[base]) << 24) |
                           (static_cast<uint32_t>(message[base + 1]) << 16) |
                           (static_cast<uint32_t>(message[base + 2]) << 8) |
                           static_cast<uint32_t>(message[base + 3]);
                }
                for (size_t i = 16; i < 80; ++i)
                {
                    w[i] = rotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                }

                uint32_t a = h0;
                uint32_t b = h1;
                uint32_t c = h2;
                uint32_t d = h3;
                uint32_t e = h4;

                for (size_t i = 0; i < 80; ++i)
                {
                    uint32_t f = 0;
                    uint32_t k = 0;
                    if (i < 20)
                    {
                        f = (b & c) | ((~b) & d);
                        k = 0x5A827999u;
                    }
                    else if (i < 40)
                    {
                        f = b ^ c ^ d;
                        k = 0x6ED9EBA1u;
                    }
                    else if (i < 60)
                    {
                        f = (b & c) | (b & d) | (c & d);
                        k = 0x8F1BBCDCu;
                    }
                    else
                    {
                        f = b ^ c ^ d;
                        k = 0xCA62C1D6u;
                    }

                    const uint32_t temp = rotateLeft(a, 5) + f + e + k + w[i];
                    e = d;
                    d = c;
                    c = rotateLeft(b, 30);
                    b = a;
                    a = temp;
                }

                h0 += a;
                h1 += b;
                h2 += c;
                h3 += d;
                h4 += e;
            }

            const std::array<uint32_t, 5> words = {h0, h1, h2, h3, h4};
            std::array<uint8_t, 20> digest = {};
            for (size_t i = 0; i < words.size(); ++i)
            {
                digest[i * 4] = static_cast<uint8_t>((words[i] >> 24) & 0xFFu);
                digest[i * 4 + 1] = static_cast<uint8_t>((words[i] >> 16) & 0xFFu);
                digest[i * 4 + 2] = static_cast<uint8_t>((words[i] >> 8) & 0xFFu);
                digest[i * 4 + 3] = static_cast<uint8_t>(words[i] & 0xFFu);
            }
            return digest;
        }

        static fs::path resolveDatabasePath(const fs::path &inputPath)
        {
            if (fs::exists(inputPath / "symbols.json") && fs::exists(inputPath / "tree.json"))
            {
                return inputPath;
            }

            const fs::path resourcePath = inputPath / "symboldb" / "app" / "src" / "main" / "resources";
            if (fs::exists(resourcePath / "symbols.json") && fs::exists(resourcePath / "tree.json"))
            {
                return resourcePath;
            }

            return inputPath;
        }

        template <size_t N>
        static std::string joinJsonChunks(const std::string_view (&chunks)[N])
        {
            size_t size = 0;
            for (std::string_view chunk : chunks)
            {
                size += chunk.size();
            }

            std::string joined;
            joined.reserve(size);
            for (std::string_view chunk : chunks)
            {
                joined.append(chunk.data(), chunk.size());
            }
            return joined;
        }
    }

    class SceSymbolScanner::Impl
    {
    public:
        bool loadDatabase(const std::string &databasePath)
        {
            m_lastError.clear();
            m_symbols.clear();
            m_root.reset();

            try
            {
                if (databasePath.empty())
                {
                    loadEmbeddedSymbols();
                    loadEmbeddedTree();
                }
                else
                {
                    const fs::path resolvedPath = resolveDatabasePath(databasePath);
                    loadSymbols(resolvedPath / "symbols.json");
                    loadTree(resolvedPath / "tree.json");
                }
                return true;
            }
            catch (const std::exception &e)
            {
                m_lastError = e.what();
                m_symbols.clear();
                m_root.reset();
                return false;
            }
        }

        std::vector<SceSymbolMatch> scan(const std::vector<Section> &sections) const
        {
            std::unordered_map<uint32_t, std::map<std::string, Candidate>> candidatesByAddress;

            if (!m_root)
            {
                return {};
            }

            for (const Section &section : sections)
            {
                if (!section.isCode || section.data == nullptr || section.size < 4)
                {
                    continue;
                }

                for (uint32_t offset = 0; offset + 4 <= section.size; offset += 4)
                {
                    const std::vector<const SymbolRecord *> symbols = findCandidateSymbols(section, offset);
                    if (symbols.empty())
                    {
                        continue;
                    }

                    for (const SymbolRecord *symbol : symbols)
                    {
                        if (symbol == nullptr || !symbol->isFunction || symbol->size == 0)
                        {
                            continue;
                        }

                        if (offset > section.size || symbol->size > section.size - offset)
                        {
                            continue;
                        }

                        if (!matchesSymbol(section, offset, *symbol))
                        {
                            continue;
                        }

                        uint32_t actualSize = symbol->size;
                        while (actualSize <= section.size - offset - 4 &&
                               readLe32(section.data + offset + actualSize) == 0)
                        {
                            actualSize += 4;
                        }

                        Candidate candidate;
                        candidate.symbol = symbol;
                        candidate.address = section.address + offset;
                        candidate.actualSize = actualSize;
                        for (const RelocationRecord &relocation : symbol->relocations)
                        {
                            if (relocation.type != RelocationType::Mips26 || relocation.symbol.empty() ||
                                relocation.symbol[0] == '<' || relocation.offset + 4u > symbol->size)
                            {
                                continue;
                            }
                            const uint32_t word = readLe32(section.data + offset + relocation.offset);
                            const uint32_t at = candidate.address + relocation.offset;
                            candidate.calls.emplace_back(relocation.symbol,
                                                         ((at + 4u) & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2));
                        }
                        candidatesByAddress[candidate.address][makeSymbolKey(*symbol)] = candidate;
                    }
                }
            }

            std::vector<SceSymbolMatch> matches = resolveCandidates(candidatesByAddress);
            addShortFunctions(sections, matches);
            return matches;
        }

        const std::string &lastError() const
        {
            return m_lastError;
        }

    private:
        std::unordered_map<std::string, SymbolRecord> m_symbols;
        std::unique_ptr<MatchNode> m_root;
        std::string m_lastError;

        void loadEmbeddedSymbols()
        {
            const std::string jsonText = joinJsonChunks(sce_symbol_database::kSymbolsJsonChunks);
            loadSymbolsJson(nlohmann::json::parse(jsonText));
        }

        void loadEmbeddedTree()
        {
            const std::string jsonText = joinJsonChunks(sce_symbol_database::kTreeJsonChunks);
            loadTreeJson(nlohmann::json::parse(jsonText));
        }

        void loadSymbols(const fs::path &path)
        {
            std::ifstream file(path);
            if (!file)
            {
                throw std::runtime_error("unable to open " + path.string());
            }

            const nlohmann::json root = nlohmann::json::parse(file);
            loadSymbolsJson(root);
        }

        void loadSymbolsJson(const nlohmann::json &root)
        {
            for (auto libraryIt = root.begin(); libraryIt != root.end(); ++libraryIt)
            {
                const std::string library = libraryIt.key();
                for (auto nameIt = libraryIt.value().begin(); nameIt != libraryIt.value().end(); ++nameIt)
                {
                    const std::string name = nameIt.key();
                    for (auto hashIt = nameIt.value().begin(); hashIt != nameIt.value().end(); ++hashIt)
                    {
                        const std::string hash = hashIt.key();
                        for (auto variantIt = hashIt.value().begin(); variantIt != hashIt.value().end(); ++variantIt)
                        {
                            SymbolRecord symbol;
                            symbol.library = library;
                            symbol.name = name;
                            symbol.hashText = hash;
                            symbol.hash = parseSha1(hash);
                            symbol.variantHash = static_cast<uint32_t>(std::stoul(variantIt.key(), nullptr, 16));

                            const nlohmann::json &jsonSymbol = variantIt.value();
                            symbol.size = jsonSymbol.value("size", 0u);

                            const std::string type = toUpperAscii(jsonSymbol.value("type", std::string()));
                            symbol.isFunction = (type == "FUNCTION" || type == "FUNC");
                            if (jsonSymbol.contains("sdk") && jsonSymbol["sdk"].is_array())
                            {
                                for (const nlohmann::json &version : jsonSymbol["sdk"])
                                {
                                    if (version.is_string())
                                        symbol.sdk.push_back(version.get<std::string>());
                                }
                            }

                            const nlohmann::json relocations =
                                jsonSymbol.value("relocations", nlohmann::json::object());
                            for (auto relocationIt = relocations.begin(); relocationIt != relocations.end(); ++relocationIt)
                            {
                                RelocationRecord relocation;
                                relocation.offset = static_cast<uint32_t>(std::stoul(relocationIt.key(), nullptr, 0));
                                relocation.type = parseRelocationType(relocationIt.value().value("type", std::string("none")));
                                relocation.symbol = relocationIt.value().value("symbol", std::string());
                                symbol.relocations.push_back(relocation);
                            }

                            m_symbols[makeSymbolKey(symbol)] = std::move(symbol);
                        }
                    }
                }
            }
        }

        void loadTree(const fs::path &path)
        {
            std::ifstream file(path);
            if (!file)
            {
                throw std::runtime_error("unable to open " + path.string());
            }

            const nlohmann::json root = nlohmann::json::parse(file);
            loadTreeJson(root);
        }

        void loadTreeJson(const nlohmann::json &root)
        {
            m_root = parseNode(root);
        }

        std::unique_ptr<MatchNode> parseNode(const nlohmann::json &jsonNode) const
        {
            auto node = std::make_unique<MatchNode>();
            node->offset = jsonNode.value("offset", 0u);

            if (jsonNode.contains("symbols"))
            {
                for (const nlohmann::json &jsonSymbol : jsonNode["symbols"])
                {
                    MatchSymbolKey symbol;
                    symbol.library = jsonSymbol.value("library", std::string());
                    symbol.name = jsonSymbol.value("name", std::string());
                    symbol.hash = jsonSymbol.value("hash", std::string());
                    symbol.variantHash = jsonSymbol.value("variant", 0u);
                    node->symbols.push_back(std::move(symbol));
                }
            }

            if (jsonNode.contains("next"))
            {
                for (const nlohmann::json &jsonEdge : jsonNode["next"])
                {
                    MatchEdge edge;
                    const nlohmann::json &match = jsonEdge["match"];
                    edge.value = match.value("value", 0u);
                    if (match.contains("relocation") && match["relocation"].contains("type"))
                    {
                        edge.relocationType = parseRelocationType(match["relocation"].value("type", std::string("none")));
                    }
                    edge.child = parseNode(jsonEdge["child"]);
                    node->next.push_back(std::move(edge));
                }
            }

            return node;
        }

        const SymbolRecord *findSymbol(const MatchSymbolKey &key) const
        {
            const auto it = m_symbols.find(makeSymbolKey(key.library, key.name, key.hash, key.variantHash));
            if (it == m_symbols.end())
            {
                return nullptr;
            }
            return &it->second;
        }

        std::vector<const SymbolRecord *> findCandidateSymbols(const Section &section, uint32_t offset) const
        {
            std::vector<const SymbolRecord *> symbols;
            std::vector<const MatchNode *> stack;
            stack.push_back(m_root.get());

            while (!stack.empty())
            {
                const MatchNode *node = stack.back();
                stack.pop_back();

                if (node == nullptr || node->offset > section.size || offset > section.size - node->offset)
                {
                    continue;
                }
                if (section.size - offset - node->offset < 4)
                {
                    continue;
                }

                const uint32_t value = readLe32(section.data + offset + node->offset);
                for (const MatchEdge &edge : node->next)
                {
                    const uint32_t mask = relocationMask(edge.relocationType);
                    if ((value & mask) != (edge.value & mask))
                    {
                        continue;
                    }

                    for (const MatchSymbolKey &key : edge.child->symbols)
                    {
                        if (const SymbolRecord *symbol = findSymbol(key))
                        {
                            symbols.push_back(symbol);
                        }
                    }

                    if (!edge.child->next.empty())
                    {
                        stack.push_back(edge.child.get());
                    }
                }
            }

            return symbols;
        }

        bool matchesSymbol(const Section &section, uint32_t offset, const SymbolRecord &symbol) const
        {
            std::vector<uint8_t> bytes(section.data + offset, section.data + offset + symbol.size);
            for (const RelocationRecord &relocation : symbol.relocations)
            {
                if (relocation.offset > bytes.size() || bytes.size() - relocation.offset < 4)
                {
                    continue;
                }

                const uint32_t value = readLe32(bytes.data() + relocation.offset);
                writeLe32(bytes.data() + relocation.offset,
                          disabledRelocationValue(relocation.type, value));
            }

            return sha1(bytes) == symbol.hash;
        }

        static std::set<std::string> identitiesOf(const std::vector<const Candidate *> &candidates)
        {
            std::set<std::string> identities;
            for (const Candidate *candidate : candidates)
            {
                identities.insert(candidate->symbol->library + '\n' + candidate->symbol->name);
            }
            return identities;
        }

        static const Candidate *largest(const std::vector<const Candidate *> &candidates)
        {
            return *std::max_element(
                candidates.begin(),
                candidates.end(),
                [](const Candidate *lhs, const Candidate *rhs)
                {
                    if (lhs->actualSize != rhs->actualSize)
                    {
                        return lhs->actualSize < rhs->actualSize;
                    }
                    return lhs->symbol->staticBitCount() < rhs->symbol->staticBitCount();
                });
        }

        // Three passes, each taking only what is unambiguous:
        //  1. matches with at least 256 bits that relocations do not touch, as
        //     the scanner always took them;
        //  2. where two names share those bits (sceSifFreeIopHeap was the
        //     120-byte routine before SDK 2.3 and sceSifFreeSysMemory is it
        //     since), the names of the SDK versions that most of the first
        //     pass's matches are found in;
        //  3. shorter matches whose every call, as the database names it, is
        //     to a function already matched under that name (a wrapper of
        //     one instruction around a call is told by whom it calls),
        //     repeated while it finds more.
        std::vector<SceSymbolMatch> resolveCandidates(
            const std::unordered_map<uint32_t, std::map<std::string, Candidate>> &candidatesByAddress) const
        {
            std::map<uint32_t, const Candidate *> accepted;

            for (const auto &[address, candidatesByKey] : candidatesByAddress)
            {
                std::vector<const Candidate *> viable;
                for (const auto &[_, candidate] : candidatesByKey)
                {
                    if (candidate.symbol != nullptr && candidate.symbol->staticBitCount() >= 256)
                    {
                        viable.push_back(&candidate);
                    }
                }
                if (!viable.empty() && identitiesOf(viable).size() == 1)
                {
                    accepted[address] = largest(viable);
                }
            }

            std::map<std::string, size_t> votes;
            for (const auto &[_, candidate] : accepted)
            {
                for (const std::string &version : candidate->symbol->sdk)
                {
                    ++votes[version];
                }
            }
            size_t most = 0;
            for (const auto &[_, count] : votes)
            {
                most = std::max(most, count);
            }
            std::set<std::string> versions;
            for (const auto &[version, count] : votes)
            {
                if (count == most)
                {
                    versions.insert(version);
                }
            }
            const auto inVersions = [&](const SymbolRecord *symbol)
            {
                if (versions.empty() || symbol->sdk.empty())
                {
                    return true;
                }
                return std::any_of(symbol->sdk.begin(), symbol->sdk.end(),
                                   [&](const std::string &version) { return versions.contains(version); });
            };

            for (const auto &[address, candidatesByKey] : candidatesByAddress)
            {
                if (accepted.contains(address))
                {
                    continue;
                }
                std::vector<const Candidate *> viable;
                for (const auto &[_, candidate] : candidatesByKey)
                {
                    if (candidate.symbol != nullptr && candidate.symbol->staticBitCount() >= 256 &&
                        inVersions(candidate.symbol))
                    {
                        viable.push_back(&candidate);
                    }
                }
                if (!viable.empty() && identitiesOf(viable).size() == 1)
                {
                    accepted[address] = largest(viable);
                }
            }

            for (bool more = true; more;)
            {
                more = false;
                std::unordered_map<uint32_t, std::string> nameAt;
                for (const auto &[address, candidate] : accepted)
                {
                    nameAt[address] = candidate->symbol->name;
                }
                for (const auto &[address, candidatesByKey] : candidatesByAddress)
                {
                    if (accepted.contains(address))
                    {
                        continue;
                    }
                    std::vector<const Candidate *> viable;
                    for (const auto &[_, candidate] : candidatesByKey)
                    {
                        if (candidate.symbol == nullptr || candidate.calls.empty() ||
                            candidate.symbol->staticBitCount() < 64 || !inVersions(candidate.symbol))
                        {
                            continue;
                        }
                        const bool callsKnown = std::all_of(
                            candidate.calls.begin(), candidate.calls.end(),
                            [&](const std::pair<std::string, uint32_t> &call)
                            {
                                const auto found = nameAt.find(call.second);
                                return found != nameAt.end() && found->second == call.first;
                            });
                        if (callsKnown)
                        {
                            viable.push_back(&candidate);
                        }
                    }
                    if (!viable.empty() && identitiesOf(viable).size() == 1)
                    {
                        accepted[address] = largest(viable);
                        more = true;
                    }
                }
            }

            std::vector<SceSymbolMatch> matches;
            matches.reserve(accepted.size());
            for (const auto &[address, best] : accepted)
            {
                SceSymbolMatch match;
                match.address = address;
                match.size = best->actualSize;
                match.name = best->symbol->name;
                match.library = best->symbol->library;
                match.hash = best->symbol->hashText;
                match.variantHash = best->symbol->variantHash;
                matches.push_back(std::move(match));
            }
            return matches;
        }

        static bool readWord(const std::vector<Section> &sections, uint32_t address, uint32_t &word)
        {
            for (const Section &section : sections)
            {
                if (section.isCode && section.data != nullptr && address >= section.address &&
                    address - section.address + 4u <= section.size)
                {
                    word = readLe32(section.data + (address - section.address));
                    return true;
                }
            }
            return false;
        }

        // kShortRules, after the database's matches: each rule's function is
        // taken where its words are, inside the stretch its library's matched
        // functions span (or right before the function it names, or as a call
        // to the function it names), and only where that is one place.
        static void addShortFunctions(const std::vector<Section> &sections, std::vector<SceSymbolMatch> &matches)
        {
            for (const ShortRule &rule : kShortRules)
            {
                const auto byName = [&](const char *name) -> const SceSymbolMatch *
                {
                    for (const SceSymbolMatch &match : matches)
                    {
                        if (match.name == name)
                        {
                            return &match;
                        }
                    }
                    return nullptr;
                };
                if (byName(rule.name) != nullptr)
                {
                    continue;
                }
                const SceSymbolMatch *callee = rule.callee != nullptr ? byName(rule.callee) : nullptr;
                if (rule.callee != nullptr && callee == nullptr)
                {
                    continue;
                }
                const auto wordsMatch = [&](uint32_t address)
                {
                    for (size_t i = 0; i < rule.count; ++i)
                    {
                        uint32_t word = 0;
                        if (!readWord(sections, address + static_cast<uint32_t>(4 * i), word))
                        {
                            return false;
                        }
                        if (static_cast<int>(i) == rule.callWord)
                        {
                            const uint32_t at = address + static_cast<uint32_t>(4 * i);
                            const uint32_t target = ((at + 4u) & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2);
                            if ((word & 0xFC000000u) != rule.words[i] || target != callee->address)
                            {
                                return false;
                            }
                        }
                        else if (word != rule.words[i])
                        {
                            return false;
                        }
                    }
                    return true;
                };
                const auto insideMatch = [&](uint32_t address)
                {
                    return std::any_of(matches.begin(), matches.end(),
                                       [&](const SceSymbolMatch &match)
                                       { return address >= match.address && address - match.address < match.size; });
                };

                std::vector<uint32_t> found;
                if (rule.before != nullptr)
                {
                    const SceSymbolMatch *after = byName(rule.before);
                    const uint32_t bytes = static_cast<uint32_t>(4 * rule.count);
                    if (after != nullptr && after->address >= bytes && wordsMatch(after->address - bytes) &&
                        !insideMatch(after->address - bytes))
                    {
                        found.push_back(after->address - bytes);
                    }
                }
                else
                {
                    uint32_t low = std::numeric_limits<uint32_t>::max(), high = 0;
                    for (const SceSymbolMatch &match : matches)
                    {
                        if (match.library == rule.library)
                        {
                            low = std::min(low, match.address);
                            high = std::max(high, match.address + match.size);
                        }
                    }
                    if (rule.callee != nullptr)
                    {
                        // A call to a known function says enough: look everywhere.
                        low = 0;
                        high = std::numeric_limits<uint32_t>::max() - 64u;
                        for (const Section &section : sections)
                        {
                            if (!section.isCode || section.data == nullptr)
                                continue;
                            for (uint32_t offset = 0; offset + 4u * rule.count <= section.size; offset += 4)
                            {
                                const uint32_t address = section.address + offset;
                                if (wordsMatch(address) && !insideMatch(address))
                                    found.push_back(address);
                            }
                        }
                    }
                    else if (low < high)
                    {
                        for (uint32_t address = low & ~3u; address < high; address += 4)
                        {
                            if (wordsMatch(address) && !insideMatch(address))
                                found.push_back(address);
                        }
                    }
                }
                if (found.size() != 1)
                {
                    continue;
                }
                SceSymbolMatch match;
                match.address = found.front();
                match.size = static_cast<uint32_t>(4 * rule.count);
                match.name = rule.name;
                match.library = rule.library;
                match.hash = "rule";
                matches.push_back(std::move(match));
            }
            std::sort(matches.begin(), matches.end(),
                      [](const SceSymbolMatch &a, const SceSymbolMatch &b) { return a.address < b.address; });
        }
    };

    SceSymbolScanner::SceSymbolScanner()
        : m_impl(std::make_unique<Impl>())
    {
    }

    SceSymbolScanner::~SceSymbolScanner() = default;

    bool SceSymbolScanner::loadDatabase(const std::string &databasePath)
    {
        return m_impl->loadDatabase(databasePath);
    }

    std::vector<SceSymbolMatch> SceSymbolScanner::scan(const std::vector<Section> &sections) const
    {
        return m_impl->scan(sections);
    }

    const std::string &SceSymbolScanner::lastError() const
    {
        return m_impl->lastError();
    }
}
