#include "MiniTest.h"
#include "runtime/ps2_lang.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

// The text in the player's language (ps2_lang.cpp): gettext catalogues read
// from folders, a sentence looked up by its English, the parts filled in, and
// which language is used. Each test makes catalogues under codes of its own
// (a language once read is kept for the run), in a folder that
// PS2X_LANG_DIR then names. The last ones read the catalogues this library
// ships, in lang/ beside it.

namespace
{
    namespace fs = std::filesystem;

    void setEnvironment(const char *name, const std::string &value)
    {
#if defined(_WIN32)
        _putenv_s(name, value.c_str());
#else
        if (value.empty())
            unsetenv(name);
        else
            setenv(name, value.c_str(), 1);
#endif
    }

    struct Folder
    {
        fs::path dir;
        explicit Folder(const char *name)
        {
            std::error_code ec;
            dir = fs::temp_directory_path(ec) / (std::string("ps2x_lang_tests_") + name);
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
        }
        ~Folder()
        {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
        void write(const fs::path &relative, const std::string &text) const
        {
            std::error_code ec;
            fs::create_directories((dir / relative).parent_path(), ec);
            std::ofstream out(dir / relative, std::ios::binary);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
        }
        std::string name() const { return dir.string(); }
    };

    const char kHeader[] = "msgid \"\"\n"
                           "msgstr \"\"\n"
                           "\"Content-Type: text/plain; charset=UTF-8\\n\"\n"
                           "\"Language: qq\\n\"\n"
                           "\"Plural-Forms: nplurals=2; plural=(n != 1);\\n\"\n"
                           "\n";

#if defined(_WIN32)
    const char kListSeparator[] = ";";
#else
    const char kListSeparator[] = ":";
#endif

    // The (context, English) of every entry of a .po or .pot, read apart
    // from the library's own reader: what that one is checked against.
    std::vector<std::pair<std::string, std::string>> entriesOf(const fs::path &file)
    {
        std::vector<std::pair<std::string, std::string>> entries;
        std::ifstream in(file, std::ios::binary);
        std::string line, context, id;
        std::string *field = nullptr;
        bool haveId = false;
        const auto quoted = [](const std::string &from, std::string *to)
        {
            const size_t open = from.find('"');
            for (size_t i = open + 1; open != std::string::npos && i < from.size() && from[i] != '"'; ++i)
            {
                if (from[i] == '\\' && i + 1 < from.size())
                {
                    const char c = from[++i];
                    *to += c == 'n' ? '\n' : c == 't' ? '\t' : c;
                }
                else
                    *to += from[i];
            }
        };
        const auto flush = [&]
        {
            if (haveId && !id.empty())
                entries.emplace_back(context, id);
            context.clear();
            id.clear();
            haveId = false;
            field = nullptr;
        };
        while (std::getline(in, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            if (line.empty())
                flush();
            else if (line[0] == '#')
                continue;
            else if (line.rfind("msgctxt", 0) == 0)
                quoted(line, field = &context);
            else if (line.rfind("msgid_plural", 0) == 0)
                field = nullptr;
            else if (line.rfind("msgid", 0) == 0)
            {
                haveId = true;
                quoted(line, field = &id);
            }
            else if (line.rfind("msgstr", 0) == 0)
                field = nullptr;
            else if (line[0] == '"' && field)
                quoted(line, field);
        }
        flush();
        return entries;
    }

    std::set<std::string> placeholdersOf(const std::string &text)
    {
        std::set<std::string> found;
        for (size_t i = 0; i + 2 < text.size(); ++i)
            if (text[i] == '{' && text[i + 1] >= '0' && text[i + 1] <= '9')
            {
                const size_t end = text.find('}', i);
                if (end != std::string::npos && end - i <= 3)
                    found.insert(text.substr(i, end - i + 1));
            }
        return found;
    }

    // The folder of catalogues this library ships: lang/, two folders up
    // from this file's.
    fs::path shippedCatalogues()
    {
        return fs::path(__FILE__).parent_path().parent_path().parent_path() / "lang";
    }
}

void register_ps2_lang_tests()
{
    MiniTest::Case("Lang", [](TestCase &tc)
                   {
        tc.Run("a catalogue is read: escapes, lines carried on, comments, contexts, and what is not to be used", [](TestCase &t)
               {
            const Folder folder("read");
            folder.write("qa.po", std::string("\xEF\xBB\xBF# a comment at the top\r\n") + kHeader +
                                      "#. a note for the translator\n"
                                      "#: src/somewhere.cpp\n"
                                      "msgid \"Play\"\n"
                                      "msgstr \"Jugar\"\n"
                                      "\n"
                                      "msgid \"A \\\"quoted\\\" word,\\ta tab\\nand a line\"\n"
                                      "msgstr \"Una palabra \\\"entre comillas\\\",\\tun tabulador\\ny una l\xC3\xADnea\"\n"
                                      "\n"
                                      "msgid \"\"\n"
                                      "\"A sentence written \"\n"
                                      "\"over three lines.\"\n"
                                      "msgstr \"\"\n"
                                      "\"Una frase escrita \"\r\n"
                                      "\"en tres l\xC3\xADneas.\"\n"
                                      "\n"
                                      "msgctxt \"heading\"\n"
                                      "msgid \"Install\"\n"
                                      "msgstr \"Instalaci\xC3\xB3n\"\n"
                                      "\n"
                                      "msgid \"Install\"\n"
                                      "msgstr \"Instalar\"\n"
                                      "\n"
                                      "#, fuzzy\n"
                                      "msgid \"Quit\"\n"
                                      "msgstr \"Salir (not looked at yet)\"\n"
                                      "\n"
                                      "msgid \"Settings\"\n"
                                      "msgstr \"\"\n"
                                      "\n"
                                      "msgctxt \"language\"\n"
                                      "msgid \"English\"\n"
                                      "msgstr \"Idioma de prueba\"\n"
                                      "\n"
                                      "#~ msgid \"Gone\"\n"
                                      "#~ msgstr \"Ya no est\xC3\xA1\"\n");
            setEnvironment("PS2X_LANG_DIR", folder.name());
            t.Equals(ps2x::setUiLanguage("qa"), std::string("qa"), "the language is used");
            t.Equals(std::string(ps2x::tr("Play")), std::string("Jugar"), "a plain entry");
            t.Equals(std::string(ps2x::tr("A \"quoted\" word,\ta tab\nand a line")),
                     std::string("Una palabra \"entre comillas\",\tun tabulador\ny una l\xC3\xADnea"),
                     "escapes, and UTF-8 as it is");
            t.Equals(std::string(ps2x::tr("A sentence written over three lines.")),
                     std::string("Una frase escrita en tres l\xC3\xADneas."),
                     "an entry carried on over lines, with either line end");
            t.Equals(std::string(ps2x::tr("Install")), std::string("Instalar"), "the entry without a context");
            t.Equals(std::string(ps2x::trc("heading", "Install")), std::string("Instalaci\xC3\xB3n"), "and the one with it");
            t.Equals(std::string(ps2x::trc("other", "Install")), std::string("Install"), "a context it has not is English");
            t.Equals(std::string(ps2x::tr("Quit")), std::string("Quit"), "a fuzzy entry is not used");
            t.Equals(std::string(ps2x::tr("Settings")), std::string("Settings"), "an empty one is English");
            t.Equals(std::string(ps2x::tr("Gone")), std::string("Gone"), "one set aside is not read");
            const char *unknown = "Not in the catalogue at all";
            t.IsTrue(ps2x::tr(unknown) == unknown, "what it has no line for comes back as it was given");
            t.Equals(std::string(ps2x::tr("")), std::string(""), "and so does nothing at all");
            bool listed = false;
            for (const ps2x::UiLanguage &language : ps2x::uiLanguages())
                if (language.code == "qa")
                {
                    listed = true;
                    t.Equals(language.name, std::string("Idioma de prueba"), "its own name is its catalogue's");
                }
            t.IsTrue(listed, "and it is in the list of languages");
            t.Equals(ps2x::setUiLanguage("en"), std::string("en"), "English again");
            t.Equals(std::string(ps2x::tr("Play")), std::string("Play"), "is the source's own");
        });

        tc.Run("the parts of a sentence are filled in, in the order the language has them", [](TestCase &t)
               {
            t.Equals(ps2x::fill("Needs {1}; {2} free.", {"3 GB", "40 GB"}), std::string("Needs 3 GB; 40 GB free."), "in order");
            t.Equals(ps2x::fill("{2} libres; {1} necesarios; {2}", {"3 GB", "40 GB"}),
                     std::string("40 GB libres; 3 GB necesarios; 40 GB"), "out of order, and one used twice");
            t.Equals(ps2x::fill("{{1}} is a brace, {3} is not there, { and } are themselves", {"a"}),
                     std::string("{1}} is a brace, {3} is not there, { and } are themselves"), "braces that are not parts");
            t.Equals(ps2x::fill("{10}{9}{1}", {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j"}), std::string("jia"),
                     "more than nine");
            ps2x::setUiLanguage("en");
            t.Equals(ps2x::trf("{1} of {2} files", 3, uint64_t(12)), std::string("3 of 12 files"), "numbers are written out");
            t.Equals(ps2x::trf("Version {1}", "0.1.0"), std::string("Version 0.1.0"), "and text is taken as it is");
            t.Equals(ps2x::trnf(1, "{1} file", "{1} files", 1), std::string("1 file"), "English's one");
            t.Equals(ps2x::trnf(4, "{1} file", "{1} files", 4), std::string("4 files"), "and its many");
        });

        tc.Run("a count takes the plural form of the language's own rule", [](TestCase &t)
               {
            const Folder folder("plural");
            folder.write("qb.po", "msgid \"\"\n"
                                  "msgstr \"\"\n"
                                  "\"Language: qb\\n\"\n"
                                  "\"Plural-Forms: nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && "
                                  "(n%100<10 || n%100>=20) ? 1 : 2);\\n\"\n"
                                  "\n"
                                  "msgid \"{1} file\"\n"
                                  "msgid_plural \"{1} files\"\n"
                                  "msgstr[0] \"{1} one-form\"\n"
                                  "msgstr[1] \"{1} few-form\"\n"
                                  "msgstr[2] \"{1} many-form\"\n"
                                  "\n"
                                  "msgid \"{1} key\"\n"
                                  "msgid_plural \"{1} keys\"\n"
                                  "msgstr[0] \"{1} one-key\"\n"
                                  "msgstr[1] \"\"\n"
                                  "msgstr[2] \"{1} many-keys\"\n");
            // Not a rule gettext could have written: the language keeps English's.
            folder.write("qc.po", "msgid \"\"\n"
                                  "msgstr \"\"\n"
                                  "\"Plural-Forms: nplurals=2; plural=(n > system(1));\\n\"\n"
                                  "\n"
                                  "msgid \"{1} file\"\n"
                                  "msgid_plural \"{1} files\"\n"
                                  "msgstr[0] \"{1} single\"\n"
                                  "msgstr[1] \"{1} several\"\n");
            setEnvironment("PS2X_LANG_DIR", folder.name());
            ps2x::setUiLanguage("qb");
            const struct
            {
                uint64_t count;
                const char *form;
            } wanted[] = {{1, "one-form"},   {2, "few-form"},   {4, "few-form"},   {5, "many-form"},  {11, "many-form"},
                          {12, "many-form"}, {21, "one-form"},  {22, "few-form"},  {25, "many-form"}, {100, "many-form"},
                          {101, "one-form"}, {111, "many-form"}, {0, "many-form"}};
            for (const auto &each : wanted)
                t.Equals(ps2x::trnf(each.count, "{1} file", "{1} files", each.count),
                         std::to_string(each.count) + " " + each.form, "the form for " + std::to_string(each.count));
            t.Equals(ps2x::trnf(3, "{1} key", "{1} keys", 3), std::string("3 keys"), "a form left empty is English");
            t.Equals(ps2x::trnf(7, "{1} key", "{1} keys", 7), std::string("7 many-keys"), "the others are used");
            t.Equals(ps2x::trnf(2, "{1} window", "{1} windows", 2), std::string("2 windows"), "an entry it has not is English");
            ps2x::setUiLanguage("qc");
            t.Equals(ps2x::trnf(1, "{1} file", "{1} files", 1), std::string("1 single"), "a rule that is none: English's, one");
            t.Equals(ps2x::trnf(9, "{1} file", "{1} files", 9), std::string("9 several"), "and many");
            ps2x::setUiLanguage("en");
        });

        tc.Run("the language asked for, its region's, the system's, and English where there is none", [](TestCase &t)
               {
            const Folder folder("choice");
            const std::string named = "msgctxt \"language\"\nmsgid \"English\"\nmsgstr \"A name\"\n\n";
            folder.write("qd.po", std::string(kHeader) + named + "msgid \"Play\"\nmsgstr \"qd-play\"\n");
            folder.write("qe-XX.po", std::string(kHeader) + named + "msgid \"Play\"\nmsgstr \"qe-XX-play\"\n");
            folder.write("en.po", std::string(kHeader) + named + "msgid \"Play\"\nmsgstr \"never read\"\n");
            // A catalogue that does not give its language's name, as a game's
            // has none where the library's own is missing.
            folder.write("qh.po", std::string(kHeader) + "msgid \"Play\"\nmsgstr \"qh-play\"\n");
            setEnvironment("PS2X_LANG_DIR", folder.name());
            t.Equals(ps2x::setUiLanguage("qd"), std::string("qd"), "a code as it is");
            t.Equals(ps2x::setUiLanguage("QD"), std::string("qd"), "whatever its case");
            t.Equals(ps2x::setUiLanguage("qd-ZZ"), std::string("qd"), "a region finds its language");
            t.Equals(ps2x::setUiLanguage("qd_ZZ.UTF-8"), std::string("qd"), "written as a locale too");
            t.Equals(ps2x::setUiLanguage("qe-xx"), std::string("qe-XX"), "a catalogue named for a region is found by it");
            t.Equals(std::string(ps2x::tr("Play")), std::string("qe-XX-play"), "and used");
            t.Equals(ps2x::setUiLanguage("qe"), std::string("en"), "but not by the language alone");
            t.Equals(ps2x::setUiLanguage("zz"), std::string("en"), "a language there is no catalogue for is English");
            t.Equals(ps2x::setUiLanguage("en"), std::string("en"), "English is the source's own");
            t.Equals(std::string(ps2x::tr("Play")), std::string("Play"), "and a file named for it is not read");
            bool english = false;
            for (const ps2x::UiLanguage &language : ps2x::uiLanguages())
                english = english || language.code == "en";
            t.IsFalse(english, "nor listed");

            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "qd-ZZ:en-US");
            t.Equals(ps2x::setUiLanguage("auto"), std::string("qd"), "auto is the system's first language");
            t.Equals(ps2x::setUiLanguage(""), std::string("qd"), "and so is nothing said");
            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "zz-ZZ:qd-ZZ:en-US");
            t.Equals(ps2x::setUiLanguage("auto"), std::string("qd"), "one there is no catalogue for is passed over");
            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "en-GB:qd-ZZ");
            t.Equals(ps2x::setUiLanguage("auto"), std::string("en"), "English before any other is English");
            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "zz-ZZ");
            t.Equals(ps2x::setUiLanguage("auto"), std::string("en"), "none of them: English");

            bool offered = false;
            for (const ps2x::UiLanguage &language : ps2x::uiLanguages())
                offered = offered || language.code == "qh";
            t.IsFalse(offered, "a language without a name of its own is not offered");
            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "qh-ZZ:qd-ZZ");
            t.Equals(ps2x::setUiLanguage("auto"), std::string("qd"), "nor taken for the system's");
            t.Equals(ps2x::setUiLanguage("qh"), std::string("qh"), "but asked for by its code it is used");
            t.Equals(std::string(ps2x::tr("Play")), std::string("qh-play"), "as far as it goes");
            setEnvironment("PS2X_UI_LANGUAGE_SYSTEM", "");
            ps2x::setUiLanguage("en");
        });

        tc.Run("catalogues of several folders make one language, the first read winning", [](TestCase &t)
               {
            const Folder first("merge_first"), second("merge_second");
            // A translator's file in the folder itself, a game's folder, and
            // the runtime's own, which is read last whatever its name sorts as.
            first.write("qf.po", std::string(kHeader) + "msgid \"Play\"\nmsgstr \"top-play\"\n");
            first.write("zgame/qf.po", std::string(kHeader) + "msgid \"Play\"\nmsgstr \"game-play\"\n\n"
                                                                 "msgid \"Quit\"\nmsgstr \"game-quit\"\n");
            first.write("ps2x/qf.po", std::string(kHeader) + "msgid \"Quit\"\nmsgstr \"runtime-quit\"\n\n"
                                                                "msgid \"Settings\"\nmsgstr \"runtime-settings\"\n\n"
                                                                "msgctxt \"language\"\nmsgid \"English\"\nmsgstr \"Merged\"\n");
            second.write("qf.po", std::string(kHeader) + "msgid \"Settings\"\nmsgstr \"second-settings\"\n\n"
                                                           "msgid \"Credits\"\nmsgstr \"second-credits\"\n");
            setEnvironment("PS2X_LANG_DIR", first.name() + kListSeparator + second.name());
            t.Equals(ps2x::setUiLanguage("qf"), std::string("qf"), "the language of four files");
            t.Equals(std::string(ps2x::tr("Play")), std::string("top-play"), "the folder's own file before the folders in it");
            t.Equals(std::string(ps2x::tr("Quit")), std::string("game-quit"), "a game's before the runtime's");
            t.Equals(std::string(ps2x::tr("Settings")), std::string("runtime-settings"), "the first folder before the second");
            t.Equals(std::string(ps2x::tr("Credits")), std::string("second-credits"), "what only the second has");
            std::string name;
            for (const ps2x::UiLanguage &language : ps2x::uiLanguages())
                if (language.code == "qf")
                    name = language.name;
            t.Equals(name, std::string("Merged"), "its name from whichever file gives it");
            ps2x::setUiLanguage("en");
        });

        tc.Run("the catalogues this library ships are read whole", [](TestCase &t)
               {
            const fs::path shipped = shippedCatalogues();
            setEnvironment("PS2X_LANG_DIR", shipped.string());
            const std::vector<std::pair<std::string, std::string>> listed = entriesOf(shipped / "ps2x.pot");
            t.IsTrue(listed.size() > 200, "the list of strings is there: " + shipped.string());
            const struct
            {
                const char *code, *name, *play, *install, *installHeading;
            } languages[] = {{"ru", "\xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9",
                              "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0\xD1\x82\xD1\x8C",
                              "\xD0\xA3\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB8\xD1\x82\xD1\x8C",
                              "\xD0\xA3\xD1\x81\xD1\x82\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xBA\xD0\xB0"},
                             {"es", "Espa\xC3\xB1ol", "Jugar", "Instalar", "Instalaci\xC3\xB3n"},
                             {"fr", "Fran\xC3\xA7" "ais", "Jouer", "Installer", "Installation"}};
            for (const auto &language : languages)
            {
                const std::string code = language.code;
                t.Equals(ps2x::setUiLanguage(code), code, code + " is there");
                t.Equals(std::string(ps2x::tr("Play")), std::string(language.play), code + ": Play");
                t.Equals(std::string(ps2x::tr("Install")), std::string(language.install), code + ": Install, the button");
                t.Equals(std::string(ps2x::trc("heading", "Install")), std::string(language.installHeading),
                         code + ": Install, the heading");
                std::string name;
                for (const ps2x::UiLanguage &each : ps2x::uiLanguages())
                    if (each.code == code)
                        name = each.name;
                t.Equals(name, std::string(language.name), code + ": its own name");
                // A count's forms, by the language's own rule: Russian's
                // three, and French's one for 0 and 1.
                if (code == "ru")
                {
                    const std::string one = " \xD0\xBE\xD1\x87\xD0\xBA\xD0\xBE", few = " \xD0\xBE\xD1\x87\xD0\xBA\xD0\xB0",
                                      many = " \xD0\xBE\xD1\x87\xD0\xBA\xD0\xBE\xD0\xB2";
                    t.Equals(ps2x::trnf(1, "{1} point", "{1} points", 1), "1" + one, "ru: one point");
                    t.Equals(ps2x::trnf(3, "{1} point", "{1} points", 3), "3" + few, "ru: three points");
                    t.Equals(ps2x::trnf(5, "{1} point", "{1} points", 5), "5" + many, "ru: five points");
                    t.Equals(ps2x::trnf(21, "{1} point", "{1} points", 21), "21" + one, "ru: twenty-one points");
                    t.Equals(ps2x::trnf(112, "{1} point", "{1} points", 112), "112" + many, "ru: a hundred and twelve");
                }
                if (code == "fr")
                {
                    t.Equals(ps2x::trnf(0, "{1} point", "{1} points", 0), std::string("0 point"), "fr: no point");
                    t.Equals(ps2x::trnf(2, "{1} point", "{1} points", 2), std::string("2 points"), "fr: two points");
                }
                // Every string of the list has a line that the reader took,
                // with the parts its English has.
                size_t missing = 0, mismatched = 0;
                std::string firstMissing, firstMismatched;
                for (const auto &[context, english] : listed)
                {
                    const char *translated = ps2x::trc(context.empty() ? nullptr : context.c_str(), english.c_str());
                    if (translated == english.c_str())
                    {
                        if (missing++ == 0)
                            firstMissing = english;
                    }
                    else if (placeholdersOf(translated) != placeholdersOf(english))
                    {
                        if (mismatched++ == 0)
                            firstMismatched = english;
                    }
                }
                t.Equals(missing, size_t(0), code + ": strings without a translation, the first: " + firstMissing);
                t.Equals(mismatched, size_t(0), code + ": translations with other parts, the first: " + firstMismatched);
            }
            ps2x::setUiLanguage("en");
            setEnvironment("PS2X_LANG_DIR", "");
        });
    });
}
