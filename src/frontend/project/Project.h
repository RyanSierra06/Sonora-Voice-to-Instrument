#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <string>

struct Project {
    juce::Uuid uuid;
    std::string name;
    juce::File projectFolder;     // ~/Documents/Sonora/Projects/MyProject/
    juce::File projectFile;       // project.sonora
    juce::File thumbnailFile;     // thumbnail.png
    juce::File metadataFile;      // .metadata.json

    juce::Time createdDate;
    juce::Time modifiedDate;
    juce::Time deletedDate;  // Set when moved to trash, empty if not in trash
    bool isInTrash = false;

    // Quick stats for display
    float bpm = 120.0f;
    int timeSignatureNum = 4;
    int timeSignatureDenom = 4;
    int trackCount = 0;
    double durationSeconds = 0.0;

    // Thumbnail image (cached in memory when loaded)
    juce::Image thumbnail;
    bool thumbnailLoaded = false;

    // Project-specific color scheme
    juce::Colour accentColor = juce::Colour(0xff4a9eff);    // Default blue
    juce::Colour playheadColor = juce::Colour(0xffff4444);  // Default red

    Project() = default;

    Project(const std::string& projectName, const juce::File& folder)
        : name(projectName), projectFolder(folder) {
        uuid = juce::Uuid();
        projectFile = folder.getChildFile("project.sonora");
        thumbnailFile = folder.getChildFile("thumbnail.png");
        metadataFile = folder.getChildFile(".metadata.json");
        createdDate = juce::Time::getCurrentTime();
        modifiedDate = createdDate;
    }

    bool isValid() const {
        return projectFile.existsAsFile();
    }

    // Convert to JSON for metadata file
    juce::var toMetadataVar() const {
        juce::DynamicObject* obj = new juce::DynamicObject();
        obj->setProperty("uuid", uuid.toString());
        obj->setProperty("name", juce::String(name));
        obj->setProperty("created", createdDate.toISO8601(true));
        obj->setProperty("modified", modifiedDate.toISO8601(true));
        if (isInTrash) {
            obj->setProperty("deleted", deletedDate.toISO8601(true));
            obj->setProperty("isInTrash", true);
        }
        obj->setProperty("bpm", bpm);
        obj->setProperty("timeSignatureNum", timeSignatureNum);
        obj->setProperty("timeSignatureDenom", timeSignatureDenom);
        obj->setProperty("trackCount", trackCount);
        obj->setProperty("durationSeconds", durationSeconds);
        obj->setProperty("accentColor", accentColor.toString());
        obj->setProperty("playheadColor", playheadColor.toString());
        return juce::var(obj);
    }

    // Load from metadata JSON
    void loadFromMetadataVar(const juce::var& v) {
        if (!v.isObject()) return;

        if (v.hasProperty("uuid"))
            uuid = juce::Uuid(v["uuid"].toString());
        if (v.hasProperty("name"))
            name = v["name"].toString().toStdString();
        if (v.hasProperty("created"))
            createdDate = juce::Time::fromISO8601(v["created"].toString());
        if (v.hasProperty("modified"))
            modifiedDate = juce::Time::fromISO8601(v["modified"].toString());
        if (v.hasProperty("deleted"))
            deletedDate = juce::Time::fromISO8601(v["deleted"].toString());
        if (v.hasProperty("isInTrash"))
            isInTrash = static_cast<bool>(v["isInTrash"]);
        if (v.hasProperty("bpm"))
            bpm = static_cast<float>(v["bpm"]);
        if (v.hasProperty("timeSignatureNum"))
            timeSignatureNum = static_cast<int>(v["timeSignatureNum"]);
        if (v.hasProperty("timeSignatureDenom"))
            timeSignatureDenom = static_cast<int>(v["timeSignatureDenom"]);
        if (v.hasProperty("trackCount"))
            trackCount = static_cast<int>(v["trackCount"]);
        if (v.hasProperty("durationSeconds"))
            durationSeconds = static_cast<double>(v["durationSeconds"]);
        if (v.hasProperty("accentColor"))
            accentColor = juce::Colour::fromString(v["accentColor"].toString());
        if (v.hasProperty("playheadColor"))
            playheadColor = juce::Colour::fromString(v["playheadColor"].toString());
    }

    // Save metadata to file
    void saveMetadata() const {
        juce::var metadata = toMetadataVar();
        juce::String json = juce::JSON::toString(metadata);
        metadataFile.replaceWithText(json);
    }

    // Load metadata from file
    void loadMetadata() {
        if (metadataFile.existsAsFile()) {
            juce::String json = metadataFile.loadFileAsString();
            juce::var metadata = juce::JSON::parse(json);
            loadFromMetadataVar(metadata);
        }
    }

    // Load thumbnail from file (always reloads to get latest version)
    void loadThumbnail() {
        if (thumbnailFile.existsAsFile()) {
            thumbnail = juce::ImageFileFormat::loadFrom(thumbnailFile);
            thumbnailLoaded = thumbnail.isValid();
        }
    }

    // Get display string for modified date
    juce::String getModifiedDateString() const {
        return modifiedDate.formatted("%b %d, %Y");
    }
};
