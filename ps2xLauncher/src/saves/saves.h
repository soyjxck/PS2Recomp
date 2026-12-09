// Saves from elsewhere, and saves to take elsewhere: the memory card of an
// installed game is a folder (game/mc0, game/mc1: runtime's MemoryCard.cpp),
// a save one folder in it, as a console's card has them. This reads the
// files players keep saves in and puts their saves in such a folder, and
// writes a save as a .psu, which emulators, console tools and other ports
// take.
//
// Read:
//   .ps2 .mcd .mc2 .bin   a whole card, as PCSX2 and console dumpers keep one
//                         (with the 16 bytes of ECC after each page or without)
//   a folder              PCSX2's folder card (it has a _pcsx2_superblock), or
//                         a card such as ours (one save in each folder), or one
//                         save (its files)
//   .psu                  one save, as uLaunchELF and the EMS adapter write it
//   .max                  one save, as Action Replay MAX writes it (LZARI)
//   .sps .xps             one save, as SharkPort and X-Port write it
// Saves of PlayStation games, which a PS2 card can hold, are left out.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ps2x::launcher::saves
{
    // A time as a card keeps it (Japan's, by convention): all 0 for none.
    struct CardTime
    {
        uint8_t second = 0, minute = 0, hour = 0, day = 0, month = 0;
        uint16_t year = 0;
    };

    struct File
    {
        std::string name;
        std::vector<uint8_t> data;
        uint16_t mode = 0; // the card's entry's, 0 for "read, write, file"
        CardTime created, modified;
    };

    struct Save
    {
        std::string name; // the folder's: "BISLPM-66360YS5"
        uint16_t mode = 0;
        CardTime created, modified;
        std::vector<File> files;
    };

    struct Found
    {
        std::vector<Save> saves;
        std::string kind;  // what was read: "a PS2 memory card (PCSX2's .ps2)", ...
        std::string error; // why nothing could be read, else ""
    };

    // Every save in `from`: a file of one of the kinds above, or a folder.
    Found read(const std::filesystem::path &from);

    // A save folder of a card such as ours: its files, as they are.
    bool readFolder(const std::filesystem::path &folder, Save *save, std::string *error);

    // Puts `save` in the card that is the folder `card` (game/mc0), as
    // card/<name>/<files>. A save of that name already there is left as it
    // is unless `replace`, and is then replaced whole (its files that the
    // new one lacks go). The save is written beside it first and swapped in,
    // so a failure leaves the card as it was.
    enum class Put
    {
        Added,
        Replaced,
        Kept,   // there already, and not `replace`
        Failed, // `error` says why
    };
    Put put(const Save &save, const std::filesystem::path &card, bool replace, std::string *error);

    // `save` as a .psu.
    bool writePsu(const Save &save, const std::filesystem::path &file, std::string *error);

    // Is the folder name a save's name a card can have (what put() takes):
    // 1 to 31 characters, none of / \ : * ? " < > |, not "." or "..".
    bool validName(const std::string &name);

    // Does a save's name start with one of `prefixes` (case ignored); true
    // for no prefixes.
    bool matches(const std::string &name, const std::vector<std::string> &prefixes);

    // Action Replay MAX's compression: Haruhiko Okumura's LZARI (1989).
    // `size` bytes out of `in`; false where `in` ends before them.
    bool lzariDecode(const uint8_t *in, size_t inSize, size_t size, std::vector<uint8_t> *out);
}

namespace ps2x::launcher
{
    // The commands (saves/cli.cpp, ps2x_launcher.h), on the cards of the game
    // installed in `base`: 0 done, 1 failed (a line says why), 2 for
    // arguments they do not take.
    int importSavesCli(const std::filesystem::path &base, const std::vector<std::string> &arguments);
    int exportSaveCli(const std::filesystem::path &base, const std::vector<std::string> &arguments);
    int listSavesCli(const std::filesystem::path &base, const std::vector<std::string> &arguments);
}
