#ifndef PS2_LANG_H
#define PS2_LANG_H

// The text of the launcher, the setup and the settings menu in the player's
// language.
//
// Every sentence those show is written in the source in English and looked
// up by that wording: tr("Play") is "Play", or what the language in use has
// for it. A language is a gettext catalogue, <code>.po ("ru.po",
// "pt-BR.po"), read from a folder named lang beside the program; one that
// has no line for a sentence, or none that is finished, shows the English.
// With no catalogue to read everything is in English, as it is written.
//
//   tr("Quit")                           a sentence as it is
//   trc("heading", "Install")            one that reads differently in two
//                                        places: the context tells them apart
//   trf("Needs {1}; {2} free.", a, b)    one with parts filled in: {1}, {2}
//                                        ... are the arguments, in any order
//                                        the language likes
//   trnf(n, "{1} file", "{1} files", n)  one that depends on a count: the
//                                        language's own plural forms
//   TR_NOOP("Display")                   one that is only stored here (a
//                                        table, a line of the settings
//                                        menu); tr() where it is shown
//
// A sentence is one string: it is not joined from translated pieces, since
// another language orders them another way. tools/lang.py reads these calls
// out of the source into lang/ps2x.pot, the list a translator starts from,
// and keeps the catalogues in lang/ in step with it.
//
// A game's own text goes the same way: the lines it adds to the settings
// menu, and what it tells the launcher of itself, are handed over in English
// (marked with TR_NOOP, for tools/lang.py) and looked up where they are
// shown. The game ships a catalogue of its own for them. A game that marks
// nothing and ships none is shown as it always was.
//
// Where catalogues are read from, first to last; of two that translate the
// same sentence the first read is the one used:
//   - the folders PS2X_LANG_DIR names, if it is set (a list, as PATH is one:
//     for a build run from its source tree), and no others;
//   - else lang beside the program, then lang in the directory the game is
//     started from (where settings.ini is).
// In such a folder: <code>.po itself, then <code>.po in each folder inside
// it, by name, with the one named ps2x, the runtime's own, last. A port
// ships lang/ps2x/ru.po (this library's lang/ru.po) and
// lang/<game>/ru.po (its own); a translator's ru.po in lang itself is read
// before both.
//
// The language: PS2X_UI_LANGUAGE in the environment, else [launcher]
// language in the settings file, else the system's. "auto" is the system's
// too, "en" the source's own, and a code with no catalogue is English. A
// regional code finds its language ("ru-RU" finds ru.po). It is settled the
// first time something here is asked for; the settings menu's line for it
// (Interface Language, on the System page, there while a catalogue is)
// changes it at once.
//
// A language is offered - listed, and taken for the system's - once a
// catalogue of it gives its own name: the entry with the context "language"
// and the text "English", which this library's list has. A game's catalogue
// where the library's is missing (a build run in its source tree) has none,
// and would leave most of a window in English; asked for by its code it is
// used all the same.
//
// tr() can be called from any thread. A catalogue once read stays in memory,
// so what tr() returned stays good when the language changes.
//
// Tests: PS2X_UI_LANGUAGE_SYSTEM=ru-RU:en-US stands in for the system's
// languages. PS2X_UI_LANGUAGE_LOG=1 lists on stderr, once each, the
// sentences the language in use has no line for: with a catalogue that has
// every string of the lists (tools/lang.py pseudo), what is listed is text
// the source did not mark.

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#ifndef TR_NOOP
#define TR_NOOP(text) text
#endif

namespace ps2x
{
    const char *tr(const char *english);
    const char *trc(const char *context, const char *english);
    // The form for `count` things; English has the two given.
    const char *trn(uint64_t count, const char *one, const char *other);

    // `text` with {1}, {2}, ... replaced by the arguments ({{ is a brace).
    std::string fill(std::string_view text, std::initializer_list<std::string> arguments);

    inline std::string langArgument(const std::string &text) { return text; }
    inline std::string langArgument(const char *text) { return text ? text : ""; }
    inline std::string langArgument(std::string_view text) { return std::string(text); }
    template <class Number>
        requires std::is_arithmetic_v<Number>
    std::string langArgument(Number number)
    {
        return std::to_string(number);
    }

    template <class... Arguments>
    std::string trf(const char *english, const Arguments &...arguments)
    {
        return fill(tr(english), {langArgument(arguments)...});
    }
    template <class... Arguments>
    std::string trcf(const char *context, const char *english, const Arguments &...arguments)
    {
        return fill(trc(context, english), {langArgument(arguments)...});
    }
    template <class... Arguments>
    std::string trnf(uint64_t count, const char *one, const char *other, const Arguments &...arguments)
    {
        return fill(trn(count, one, other), {langArgument(arguments)...});
    }

    struct UiLanguage
    {
        std::string code; // "ru", "pt-BR": its catalogue's name
        std::string name; // its own name, as its catalogue gives it
    };

    // The translations there are to offer, by code: those that give their
    // own name. English is not in the list: none, and everything is in
    // English.
    std::vector<UiLanguage> uiLanguages();

    // Use `code`: "" or "auto" the system's language, "en" English, else
    // that translation, or its language's ("ru-RU" finds "ru"). Returns the
    // code now in use ("en" when there is no translation for it).
    std::string setUiLanguage(const std::string &code);

    // The code in use.
    std::string uiLanguage();

    // Has the player, or a test, said which: PS2X_UI_LANGUAGE is set, or the
    // settings file has a [launcher] language. While nothing has, the first
    // window a player sees asks (the launcher's and the setup's Language
    // page).
    bool uiLanguageChosen();
}

#endif // PS2_LANG_H
