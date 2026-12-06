#pragma once

// The disc overlay: a folder whose files stand in for the disc's own files of
// the same names. A game that keeps another version of some of its disc's
// files beside the release's sets it, from its settings, before the game reads
// its disc (Drakengard 2 keeps the undub's four archives in game/undub, with
// the English ones in game/, and a setting says which the game is given). Off
// unless a game sets it: then nothing here is looked at.
//
// Every way a game reaches its disc goes through it:
//   - a search by name, sceCdSearchFile (Kernel/Stubs/Helpers/Support.h): the
//     overlay's file is given its own sector numbers, and the sector reads
//     that follow (sceCdRead, sceCdReadChain, sceCdStRead) read it, on a disc
//     image as well as in a folder;
//   - a cdrom0: path through the file system: sceOpen and the rest, and the
//     IOP's module loader (PS2Vfs::resolveHostPath), and LoadExecPS2
//     (translatePs2Path in Kernel/Syscalls/Helpers/Runtime.h);
//   - the IOP's own disc, which ps2xIOP makes from the folder's files, each
//     found through the host's cdrom0: path (translateGuestPath), so the
//     overlay's file with its own size.
//
// The overlay is read once, when it is set: the names of its files, compared
// without regard to case, with their folders ("MODULES/X.IRX" in it stands
// for that file of the disc's MODULES folder). Each file it serves is said
// once in the log, with the way it was asked for.

#include <filesystem>
#include <string_view>

namespace ps2x::disc
{
    // The folder; empty for none (the default). Set before the game first
    // reads its disc: a game's override at its entry point is the place.
    // False, and no overlay, where the folder cannot be read.
    bool setOverlay(const std::filesystem::path &folder);
    std::filesystem::path overlay();

    // The overlay's file for a path on the disc, as a game names it
    // ("\\D_VOICE.BIN;1", "cdrom0:\\MODULES\\X.IRX;1", "D_VOICE.BIN"): true
    // with *file where the overlay has one. `way` names the caller, for the
    // log ("sceCdSearchFile", "file system").
    bool overlayFile(std::string_view discPath, std::filesystem::path *file, const char *way);
}
