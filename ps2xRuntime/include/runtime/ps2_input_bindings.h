#ifndef PS2_INPUT_BINDINGS_H
#define PS2_INPUT_BINDINGS_H

// The keys of the keyboard and mouse as the settings file binds them to the
// pad ([input], ps2_pad.cpp): what there is to bind, and the word the file
// has for a key. For a settings page that lists the bindings and takes a new
// key for one.

#include <cstddef>

// One line of [input] that takes keys.
struct Ps2xInputBinding
{
    const char *key;       // its name in the file: "cross", "stick_up"
    const char *label;     // for a settings page: "Cross", "Left Stick Up"
    const char *otherwise; // the keys it has when the file says nothing: "space, x"
};

// All of them, in the order a settings page lists them.
const Ps2xInputBinding *ps2xInputBindings(size_t *count);

// The word [input] has for a key as raylib numbers it, or for a mouse
// button as 1000 + raylib's number: "space", "f5", "kp0", "mouse1". "" for
// a key that cannot be bound.
const char *ps2xInputKeyWord(int key);

// The key such a word means, named for a settings page: "Space", "F5",
// "Numpad 0", "Left Shift", "Left Mouse Button". "" for a word that names no
// key.
const char *ps2xInputWordName(const char *word);

#endif
