#pragma once

#include <functional>
#include <string>
#include <vector>

// mkw100: the F10 menu (docs/mkw100/f10-menu.md). Two halves that meet by a key such as "local_vs.laps":
//
//  - settings_menu_table.cpp says what is in the menu: one Row for each setting, in the order they are shown, with its group, name and help.
//  - The file a setting belongs to says how to read and change it (a Value, handed over with Bind); it also writes Config.toml.
//
// settings_menu.cpp draws them. A new setting is one Row and one Bind. A Value without a Row is still shown, under Advanced of "Screen and
// sound" by its key, so that none gets lost.
//
// All of it runs on the thread that draws ImGui, and only while the menu is open.
namespace SettingsMenu {

enum class Group : int { Race, Racers, Items, Elimination, Chaos, Screen, Controls, Recording, Online, Count };

enum class Kind {
    Switch,   // 0 or 1
    Choice,   // one of `choices`, the first one for the lowest value
    Slider,   // a number, with - and +
    Button,   // `choices` has its text; a click calls set(1)
    Control,  // the setting draws its own control, at the right
    Block,    // it draws itself, below its name, over the whole width
    Fold,     // the same, only after "Open"
};

struct Row {
    Group group = Group::Race;
    bool advanced = false;          // in the closed part at the bottom of the group
    const char* section = "";       // the heading above; rows with the same one stand together
    const char* key = "";
    Kind kind = Kind::Switch;
    const char* label = "";
    const char* help = "";          // the bar at the bottom
    std::vector<const char*> choices{};
    const char* format = "%d";      // of a slider
    const char* least = nullptr;    // what a slider says at its lowest value, if not the number
    const char* most = nullptr;     // and at its highest
    int step = 1;                   // of - and +
    bool logarithmic = false;
    const char* fps = nullptr;      // what it costs, in red (measured numbers only: docs/mkw100/racers-1024.md, "What costs FPS")
    bool restart = false;           // counts from the next start of the game: the menu says so once it is changed
    const char* under = nullptr;    // the key of the setting it belongs to, or several with | between: indented, grey while all of them are 0
    const char* words = "";         // more words to find it by
};
const std::vector<Row>& Table();

struct Value {
    std::function<int()> get{};
    std::function<void(int)> set{};            // also saves it
    int normal = 0, low = 0, high = 1;
    std::function<bool()> shown{};             // empty: always. For settings of one product, or one system
    std::function<bool()> live{};              // empty: always. False: grey
    std::function<bool(int)> allowed{};        // Choice: whether this value can be chosen now
    std::function<bool()> changed{};           // empty: get() is not `normal`
    std::function<void()> reset{};             // empty: set(normal)
    std::function<std::string()> note{};       // more for the help bar that depends on something
    std::function<void(float)> draw{};         // Control, Block, Fold: the width there is
    std::function<bool()> waiting{};           // changed, but it needs a restart of the game. Empty: for a Row with `restart`, get() is not what it was at first
    std::function<void()> leave{};             // the page is left or the menu closed: keep what was typed. Makes no ImGui calls
};
void Bind(const std::string& key, Value value);

struct Wishes { bool hide = false, quit = false; };
Wishes Draw(const std::string& version, const std::string& build);
inline constexpr const char* kAdvanced = "advanced";
void Show(Group group, const char* unfold = nullptr);  // the page to open; unfold: the key of a Fold, or kAdvanced for its closed part
void Hide();                                           // from inside a setting's draw or set: close the menu
void Leave();                                          // the menu was closed
bool Back();                                           // Escape: true if the menu has a use for it (a list or field is open, or a search)
void Navigate(bool on);                                // arrow keys and gamepad move in ImGui's windows

// Fonts and colours. The menu has text of its own size (the system's sans-serif font, or ImGui's own if there is none), which follows the
// display scaling and the window. LoadFonts: once, before the first frame.
void LoadFonts();
class Look {
public:
    Look();
    ~Look();
    Look(const Look&) = delete;
    Look& operator=(const Look&) = delete;
};
void PushBig();  // for a number or a heading
void PopBig();
void Warning(const std::string& text);  // a line in the menu's warning colour, for what still needs a restart

} // namespace SettingsMenu
