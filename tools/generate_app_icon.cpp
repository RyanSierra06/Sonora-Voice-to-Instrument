#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <vector>

namespace {

constexpr const char* sidebarProjectIconUtf8 = "\xf0\x9f\x93\x84";

struct IconEntry {
    const char type[4];
    const char* filename;
    int size;
};

const std::array<IconEntry, 10> iconEntries {{
    {{ 'i', 'c', 'p', '4' }, "icon_16x16.png",       16   },
    {{ 'i', 'c', '1', '1' }, "icon_16x16@2x.png",    32   },
    {{ 'i', 'c', 'p', '5' }, "icon_32x32.png",       32   },
    {{ 'i', 'c', '1', '2' }, "icon_32x32@2x.png",    64   },
    {{ 'i', 'c', '0', '7' }, "icon_128x128.png",     128  },
    {{ 'i', 'c', '1', '3' }, "icon_128x128@2x.png",  256  },
    {{ 'i', 'c', '0', '8' }, "icon_256x256.png",     256  },
    {{ 'i', 'c', '1', '4' }, "icon_256x256@2x.png",  512  },
    {{ 'i', 'c', '0', '9' }, "icon_512x512.png",     512  },
    {{ 'i', 'c', '1', '0' }, "icon_512x512@2x.png",  1024 },
}};

void writeBigEndianUInt32(juce::OutputStream& out, uint32_t value) {
    out.writeByte(static_cast<char>((value >> 24) & 0xff));
    out.writeByte(static_cast<char>((value >> 16) & 0xff));
    out.writeByte(static_cast<char>((value >> 8) & 0xff));
    out.writeByte(static_cast<char>(value & 0xff));
}

juce::Image renderIcon(int size) {
    juce::Image image(juce::Image::ARGB, size, size, true);
    juce::Graphics g(image);

    g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
    g.fillAll(juce::Colours::transparentBlack);

    // Full-bleed rounded tile so the icon reads as a grounded app tile rather
    // than a small shape floating in a transparent margin (that inset made
    // macOS render a detached drop shadow). Two flat colours only: the tile is
    // the home-page header bar that sits behind the "[logo] SONORA" mark
    // (DAWColors::panel #1a1a1a), and the glyph below is the same off-white the
    // in-app SONORA logo uses (DAWColors::text #e8e8e8).
    auto tile = juce::Rectangle<float>(0.0f, 0.0f,
                                       static_cast<float>(size),
                                       static_cast<float>(size));

    g.setColour(juce::Colour(0xff1a1a1a));
    g.fillRoundedRectangle(tile, static_cast<float>(size) * 0.20f);

    // The recent-project mark is the same glyph as HomeSidebar::SidebarItem,
    // but the app icon renders it MUCH larger than the 12px sidebar item and in
    // the off-white logo colour (#e8e8e8) so it fills the tile like a proper app
    // icon, matching the "[logo] SONORA" header mark. drawText sizes
    // by the font line box (leaving the glyph tiny and off-centre), so instead
    // measure the glyph's real outline and scale that to fill the tile.
    juce::GlyphArrangement ga;
    ga.addLineOfText(juce::Font(juce::FontOptions().withHeight(256.0f)),
                     juce::String(sidebarProjectIconUtf8), 0.0f, 0.0f);
    juce::Path glyphPath;
    ga.createPath(glyphPath);

    if (! glyphPath.isEmpty()) {
        const float fill = 0.76f;  // glyph fills 76% of the tile (the size knob)

        // The mark is tall/narrow and bottom-heavy (round loop low, thin tail
        // high), so bounding-box centring leaves its visual mass sitting low.
        // Raise it so the ink centroid — not just the bbox — lands on the tile
        // centre (measured: centroid is ~2.3% of glyph height below bbox centre).
        const float opticalLift = 0.023f;
        auto centre = tile.getCentre()
                          .translated(0.0f, -tile.getHeight() * fill * opticalLift);
        auto target = juce::Rectangle<float>(tile.getWidth() * fill,
                                             tile.getHeight() * fill)
                          .withCentre(centre);

        g.setColour(juce::Colour(0xffe8e8e8));
        g.fillPath(glyphPath,
                   juce::RectanglePlacement(juce::RectanglePlacement::centred)
                       .getTransformToFit(glyphPath.getBounds(), target));
    }

    return image;
}

bool writePng(const juce::File& file, const juce::Image& image, juce::MemoryBlock& pngData) {
    juce::PNGImageFormat png;
    juce::MemoryOutputStream pngStream(pngData, false);

    if (! png.writeImageToStream(image, pngStream))
        return false;

    file.deleteFile();
    if (auto stream = file.createOutputStream())
        return stream->write(pngData.getData(), pngData.getSize());

    return false;
}

bool writeIcns(const juce::File& file, const std::vector<std::pair<IconEntry, juce::MemoryBlock>>& pngs) {
    uint32_t totalSize = 8;
    for (const auto& entry : pngs)
        totalSize += static_cast<uint32_t>(8 + entry.second.getSize());

    file.deleteFile();
    auto stream = file.createOutputStream();
    if (stream == nullptr)
        return false;

    stream->write("icns", 4);
    writeBigEndianUInt32(*stream, totalSize);

    for (const auto& entry : pngs) {
        stream->write(entry.first.type, 4);
        writeBigEndianUInt32(*stream, static_cast<uint32_t>(8 + entry.second.getSize()));
        stream->write(entry.second.getData(), entry.second.getSize());
    }

    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    juce::ScopedJuceInitialiser_GUI juceInit;

    const juce::File projectRoot = argc > 1
        ? juce::File(argv[1])
        : juce::File::getCurrentWorkingDirectory();

    const auto resourcesDir = projectRoot.getChildFile("resources");
    const auto iconsetDir = resourcesDir.getChildFile("appicon").getChildFile("Sonora.iconset");
    const auto icnsFile = resourcesDir.getChildFile("Sonora.icns");

    if (! iconsetDir.createDirectory()) {
        std::cerr << "Could not create " << iconsetDir.getFullPathName() << "\n";
        return 1;
    }

    std::vector<std::pair<IconEntry, juce::MemoryBlock>> pngs;
    pngs.reserve(iconEntries.size());

    for (const auto& entry : iconEntries) {
        auto image = renderIcon(entry.size);
        juce::MemoryBlock pngData;

        if (! writePng(iconsetDir.getChildFile(entry.filename), image, pngData)) {
            std::cerr << "Could not write " << entry.filename << "\n";
            return 1;
        }

        pngs.emplace_back(entry, std::move(pngData));
    }

    if (! writeIcns(icnsFile, pngs)) {
        std::cerr << "Could not write " << icnsFile.getFullPathName() << "\n";
        return 1;
    }

    std::cout << "Wrote " << icnsFile.getRelativePathFrom(projectRoot) << "\n";
    return 0;
}
