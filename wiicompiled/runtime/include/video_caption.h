#pragma once

#include <cstdint>
#include <string>

// mkw100: writing on the pictures of a recorded video (race_recorder.cpp). They are taken before anything the runtime itself draws over
// the game, so a line that belongs in the video has to be put on it here.
namespace VideoCaption {

// Whose view it is (hle/race_display.cpp), at the left edge: over the game's place number, or, large, where that number is. Shares of
// the picture's height (left: of its width); on the screen the same.
struct View {
    std::string line;
    std::string below;   // smaller, under it
    bool large = false;
    bool operator==(const View&) const = default;
    template <class See> void SaveStateFields(See&& see) { see(line, below, large); }  // save_state.h
};
struct ViewPlace { float left, top, size, belowTop, belowSize; };
inline ViewPlace PlaceOf(const View& view) {
    return view.large ? ViewPlace{0.05f, 0.785f, 0.060f, 0.855f, 0.036f} : ViewPlace{0.05f, view.below.empty() ? 0.665f : 0.625f, 0.050f, 0.680f, 0.032f};
}

struct Text {
    std::string line;    // at the top, in the middle
    std::string banner;  // yellow and a little larger, for a moment in its place
    bool alarm = false;  // the line in red
    View view;
    bool operator==(const Text&) const = default;
    template <class See> void SaveStateFields(See&& see) { see(line, banner, alarm, view); }
};

// On an NV12 picture without gaps. One thread only. Without a font on this system it does nothing.
void Draw(uint8_t* picture, uint32_t width, uint32_t height, const Text& text);

} // namespace VideoCaption
