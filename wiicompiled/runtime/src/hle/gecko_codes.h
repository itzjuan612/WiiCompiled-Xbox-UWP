#pragma once

struct CpuContext;
struct PADStatus;

// mkw100: a player's own Gecko codes (docs/mkw100/gecko-codes.md). gecko_to_kamek.py checks the
// player's code lists and builds the parts that change game code into this exe; the lists themselves
// are in the module too, and Frame runs them as a console's code handler does: once per frame.
namespace GeckoCodes {

// Input::Manager::Update (netplay.cpp), after the controllers were read.
void Frame(CpuContext* ctx);

// PADRead (pad.cpp), all four ports: fills the game's own GameCube input buffer at 0x80348200, which
// "hold a button" codes read. The game's PADRead filled it from the hardware; MKW100's doesn't need it.
void NotePads(const PADStatus* statuses);

} // namespace GeckoCodes
