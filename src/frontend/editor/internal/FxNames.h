#pragma once

#include <juce_core/juce_core.h>
#include <string>

// Raw FX filename stem -> display name: underscores to spaces, Title Case
// (e.g. "air_shimmer_riser" -> "Air Shimmer Riser"). Used for the FX browser
// menu rows and (via entry.label) the inserted clip's name + badge.
static juce::String prettifyFxName(const juce::String& raw) {
    std::string s = raw.toStdString();
    bool startOfWord = true;
    for (char& ch : s) {
        if (ch == '_') ch = ' ';
        if (ch == ' ') { startOfWord = true; continue; }
        if (startOfWord && ch >= 'a' && ch <= 'z') ch -= ('a' - 'A');
        startOfWord = false;
    }
    return juce::String(s);
}
