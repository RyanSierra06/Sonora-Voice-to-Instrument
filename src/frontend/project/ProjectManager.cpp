#include "project/ProjectManager.h"
#include "editor/core/MainComponent.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/effects/PhaserEffect.h"
#include "fx/effects/LoFiEffect.h"
#include "fx/effects/TapeEffect.h"
#include "fx/effects/TelephoneEffect.h"
#include "fx/effects/FlangerEffect.h"
#include "fx/effects/TremoloEffect.h"
#include "fx/effects/AutoPanEffect.h"
#include "fx/CppFxChain.h"
#include <algorithm>
#include <limits>
#include <cstring>
#include <mutex>
#include <unordered_map>

ProjectManager& ProjectManager::getInstance() {
    static ProjectManager instance;
    return instance;
}

juce::File ProjectManager::getProjectsDirectory() const {
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Sonora")
        .getChildFile("Projects");
}

juce::File ProjectManager::getTrashDirectory() const {
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Sonora")
        .getChildFile("Trash");
}

void ProjectManager::ensureProjectsDirectoryExists() {
    juce::File dir = getProjectsDirectory();
    if (!dir.exists()) {
        dir.createDirectory();
    }
}

void ProjectManager::ensureTrashDirectoryExists() {
    juce::File dir = getTrashDirectory();
    if (!dir.exists()) {
        dir.createDirectory();
    }
}

std::vector<Project> ProjectManager::discoverProjects() {
    std::vector<Project> projects;
    juce::File projectsDir = getProjectsDirectory();

    if (!projectsDir.exists()) {
        return projects;
    }

    // Iterate through subdirectories
    for (const auto& entry : juce::RangedDirectoryIterator(projectsDir, false, "*", juce::File::findDirectories)) {
        juce::File folder = entry.getFile();
        juce::File projectFile = folder.getChildFile("project.sonora");

        if (projectFile.existsAsFile()) {
            Project project;
            project.name = folder.getFileName().toStdString();
            project.projectFolder = folder;
            project.projectFile = projectFile;
            project.thumbnailFile = folder.getChildFile("thumbnail.png");
            project.metadataFile = folder.getChildFile(".metadata.json");

            // Load metadata if available
            project.loadMetadata();

            // If no metadata, use file modification time
            if (project.modifiedDate == juce::Time()) {
                project.modifiedDate = projectFile.getLastModificationTime();
            }
            if (project.createdDate == juce::Time()) {
                project.createdDate = projectFile.getCreationTime();
            }

            projects.push_back(project);
        }
    }

    return projects;
}

void ProjectManager::refreshProjectList() {
    cachedProjects = discoverProjects();
    sortProjects(currentSortOrder);

    if (onProjectListChanged) {
        onProjectListChanged();
    }
}

Project ProjectManager::createNewProject(const std::string& name,
                                         const juce::Colour& initialAccentColor) {
    ensureProjectsDirectoryExists();

    // Create unique folder name
    std::string safeName = generateUniqueProjectName(name);
    juce::File projectFolder = getProjectsDirectory().getChildFile(juce::String(safeName));

    // Create the folder
    projectFolder.createDirectory();

    // Create project
    Project project(safeName, projectFolder);
    project.accentColor = initialAccentColor;
    project.playheadColor = initialAccentColor;  // Also set playhead to match homescreen color

    // Create empty project.sonora file with default content
    juce::DynamicObject* projectData = new juce::DynamicObject();
    projectData->setProperty("version", 1);
    projectData->setProperty("sampleRate", 44100);
    projectData->setProperty("playheadPosition", 0);
    projectData->setProperty("bpm", 120.0);
    projectData->setProperty("timeSignatureNum", 4);
    projectData->setProperty("timeSignatureDenom", 4);

    // Create default empty tracks
    juce::Array<juce::var> trackArray;
    for (int i = 0; i < 7; i++) {
        juce::DynamicObject* trackObj = new juce::DynamicObject();
        trackObj->setProperty("name", juce::String("Track " + std::to_string(i + 1)));
        trackObj->setProperty("muted", false);
        trackObj->setProperty("solo", false);
        trackObj->setProperty("volume", 1.0f);
        trackObj->setProperty("clips", juce::Array<juce::var>());
        trackArray.add(juce::var(trackObj));
    }
    projectData->setProperty("tracks", trackArray);

    juce::var projectVar(projectData);
    juce::String json = juce::JSON::toString(projectVar);
    if (project.projectFile.replaceWithText(json))
        noteProjectJsonWritten(project.projectFile, json);

    // Save metadata
    project.trackCount = 7;
    project.saveMetadata();

    // Add to cache and notify
    cachedProjects.push_back(project);
    sortProjects(currentSortOrder);

    if (onProjectListChanged) {
        onProjectListChanged();
    }

    return project;
}

bool ProjectManager::deleteProject(const Project& project) {
    // deleteProject now moves to trash instead of permanent deletion
    return moveToTrash(project);
}

bool ProjectManager::moveToTrash(const Project& project) {
    if (!project.projectFolder.exists()) {
        return false;
    }

    ensureTrashDirectoryExists();

    // Generate unique name in trash folder
    juce::String trashName = juce::String(project.name);
    juce::File trashFolder = getTrashDirectory().getChildFile(trashName);

    // If already exists in trash, add timestamp
    if (trashFolder.exists()) {
        juce::String timestamp = juce::Time::getCurrentTime().formatted("_%Y%m%d_%H%M%S");
        trashName += timestamp;
        trashFolder = getTrashDirectory().getChildFile(trashName);
    }

    // Move the folder to trash
    if (project.projectFolder.moveFileTo(trashFolder)) {
        // Update metadata to mark as trashed
        Project trashedProject = project;
        trashedProject.projectFolder = trashFolder;
        trashedProject.projectFile = trashFolder.getChildFile("project.sonora");
        trashedProject.thumbnailFile = trashFolder.getChildFile("thumbnail.png");
        trashedProject.metadataFile = trashFolder.getChildFile(".metadata.json");
        trashedProject.isInTrash = true;
        trashedProject.deletedDate = juce::Time::getCurrentTime();
        trashedProject.saveMetadata();

        // Remove from active projects cache
        cachedProjects.erase(
            std::remove_if(cachedProjects.begin(), cachedProjects.end(),
                [&project](const Project& p) {
                    return p.projectFolder == project.projectFolder;
                }),
            cachedProjects.end());

        // Add to trash cache
        cachedTrashedProjects.push_back(trashedProject);

        // Drop any preloaded audio for this (now-trashed) project.
        invalidateProjectCache(project.projectFolder);

        if (onProjectListChanged) {
            onProjectListChanged();
        }

        return true;
    }

    return false;
}

bool ProjectManager::restoreFromTrash(const Project& project) {
    if (!project.projectFolder.exists() || !project.isInTrash) {
        return false;
    }

    ensureProjectsDirectoryExists();

    // Generate unique name in projects folder
    std::string restoredName = generateUniqueProjectName(project.name);
    juce::File restoredFolder = getProjectsDirectory().getChildFile(juce::String(restoredName));

    // Move the folder back to projects
    if (project.projectFolder.moveFileTo(restoredFolder)) {
        // Update metadata to mark as not trashed
        Project restoredProject = project;
        restoredProject.name = restoredName;
        restoredProject.projectFolder = restoredFolder;
        restoredProject.projectFile = restoredFolder.getChildFile("project.sonora");
        restoredProject.thumbnailFile = restoredFolder.getChildFile("thumbnail.png");
        restoredProject.metadataFile = restoredFolder.getChildFile(".metadata.json");
        restoredProject.isInTrash = false;
        restoredProject.deletedDate = juce::Time();
        restoredProject.modifiedDate = juce::Time::getCurrentTime();
        restoredProject.saveMetadata();

        // Remove from trash cache
        cachedTrashedProjects.erase(
            std::remove_if(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [&project](const Project& p) {
                    return p.projectFolder == project.projectFolder;
                }),
            cachedTrashedProjects.end());

        // Add to active projects cache
        cachedProjects.push_back(restoredProject);
        sortProjects(currentSortOrder);

        if (onProjectListChanged) {
            onProjectListChanged();
        }

        return true;
    }

    return false;
}

bool ProjectManager::permanentlyDeleteProject(const Project& project) {
    if (!project.projectFolder.exists()) {
        return false;
    }

    // Permanently delete the folder
    bool success = project.projectFolder.deleteRecursively();

    if (success) {
        // Remove from trash cache
        cachedTrashedProjects.erase(
            std::remove_if(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [&project](const Project& p) {
                    return p.projectFolder == project.projectFolder;
                }),
            cachedTrashedProjects.end());

        if (onProjectListChanged) {
            onProjectListChanged();
        }
    }

    return success;
}

void ProjectManager::emptyTrash() {
    for (const auto& project : cachedTrashedProjects) {
        project.projectFolder.deleteRecursively();
    }
    cachedTrashedProjects.clear();

    if (onProjectListChanged) {
        onProjectListChanged();
    }
}

void ProjectManager::cleanupOldTrashedProjects() {
    juce::Time now = juce::Time::getCurrentTime();
    juce::RelativeTime retentionPeriod = juce::RelativeTime::days(TRASH_RETENTION_DAYS);

    std::vector<Project> toDelete;

    for (const auto& project : cachedTrashedProjects) {
        if (project.deletedDate != juce::Time()) {
            juce::RelativeTime age = now - project.deletedDate;
            if (age > retentionPeriod) {
                toDelete.push_back(project);
            }
        }
    }

    // Delete silently without triggering callbacks (called during initialization)
    for (const auto& project : toDelete) {
        if (project.projectFolder.exists()) {
            project.projectFolder.deleteRecursively();
        }
        cachedTrashedProjects.erase(
            std::remove_if(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [&project](const Project& p) {
                    return p.projectFolder == project.projectFolder;
                }),
            cachedTrashedProjects.end());
    }
}

std::vector<Project> ProjectManager::discoverTrashedProjects() {
    std::vector<Project> projects;
    juce::File trashDir = getTrashDirectory();

    if (!trashDir.exists()) {
        return projects;
    }

    // Iterate through subdirectories
    for (const auto& entry : juce::RangedDirectoryIterator(trashDir, false, "*", juce::File::findDirectories)) {
        juce::File folder = entry.getFile();
        juce::File projectFile = folder.getChildFile("project.sonora");

        if (projectFile.existsAsFile()) {
            Project project;
            project.name = folder.getFileName().toStdString();
            project.projectFolder = folder;
            project.projectFile = projectFile;
            project.thumbnailFile = folder.getChildFile("thumbnail.png");
            project.metadataFile = folder.getChildFile(".metadata.json");
            project.isInTrash = true;

            // Load metadata if available
            project.loadMetadata();

            // If no deleted date in metadata, use folder modification time
            if (project.deletedDate == juce::Time()) {
                project.deletedDate = folder.getLastModificationTime();
            }

            projects.push_back(project);
        }
    }

    return projects;
}

void ProjectManager::refreshTrashList() {
    cachedTrashedProjects = discoverTrashedProjects();

    // Sort by deleted date (most recent first)
    std::sort(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
        [](const Project& a, const Project& b) {
            return a.deletedDate > b.deletedDate;
        });

    // Cleanup old projects
    cleanupOldTrashedProjects();
}

bool ProjectManager::renameProject(Project& project, const std::string& newName) {
    if (newName.empty() || projectNameExists(newName)) {
        return false;
    }

    juce::File newFolder = getProjectsDirectory().getChildFile(juce::String(newName));
    const juce::File oldFolder = project.projectFolder;

    // Rename the folder
    if (project.projectFolder.moveFileTo(newFolder)) {
        // The audio cache is keyed by folder path; the old key is now stale.
        invalidateProjectCache(oldFolder);
        project.name = newName;
        project.projectFolder = newFolder;
        project.projectFile = newFolder.getChildFile("project.sonora");
        project.thumbnailFile = newFolder.getChildFile("thumbnail.png");
        project.metadataFile = newFolder.getChildFile(".metadata.json");
        project.modifiedDate = juce::Time::getCurrentTime();
        project.saveMetadata();

        // The in-memory project LIST cache (what the home screen rebuilds its
        // cards from) is keyed by folder too - update the matching entry in place
        // so refreshProjectList() shows the new name instead of the stale one.
        for (auto& cachedProject : cachedProjects) {
            if (cachedProject.projectFolder == oldFolder) {
                cachedProject.name = newName;
                cachedProject.projectFolder = project.projectFolder;
                cachedProject.projectFile = project.projectFile;
                cachedProject.thumbnailFile = project.thumbnailFile;
                cachedProject.metadataFile = project.metadataFile;
                cachedProject.modifiedDate = project.modifiedDate;
                break;
            }
        }

        if (onProjectListChanged) {
            onProjectListChanged();
        }

        return true;
    }

    return false;
}

bool ProjectManager::duplicateProject(const Project& source, const std::string& newName) {
    std::string uniqueName = generateUniqueProjectName(newName);
    juce::File newFolder = getProjectsDirectory().getChildFile(juce::String(uniqueName));

    // Copy the entire folder
    if (source.projectFolder.copyDirectoryTo(newFolder)) {
        // Create project entry
        Project newProject;
        newProject.name = uniqueName;
        newProject.projectFolder = newFolder;
        newProject.projectFile = newFolder.getChildFile("project.sonora");
        newProject.thumbnailFile = newFolder.getChildFile("thumbnail.png");
        newProject.metadataFile = newFolder.getChildFile(".metadata.json");
        newProject.uuid = juce::Uuid(); // New UUID
        newProject.createdDate = juce::Time::getCurrentTime();
        newProject.modifiedDate = newProject.createdDate;
        newProject.bpm = source.bpm;
        newProject.timeSignatureNum = source.timeSignatureNum;
        newProject.timeSignatureDenom = source.timeSignatureDenom;
        newProject.trackCount = source.trackCount;
        newProject.durationSeconds = source.durationSeconds;
        newProject.saveMetadata();

        cachedProjects.push_back(newProject);
        sortProjects(currentSortOrder);

        if (onProjectListChanged) {
            onProjectListChanged();
        }

        return true;
    }

    return false;
}

bool ProjectManager::projectNameExists(const std::string& name) const {
    juce::File folder = getProjectsDirectory().getChildFile(juce::String(name));
    return folder.exists();
}

std::string ProjectManager::generateUniqueProjectName(const std::string& baseName) const {
    std::string name = baseName;

    // Remove invalid characters
    juce::String safeName = juce::String(name).removeCharacters(":/\\*?\"<>|");
    if (safeName.isEmpty()) {
        safeName = "Untitled Project";
    }
    name = safeName.toStdString();

    if (!projectNameExists(name)) {
        return name;
    }

    // Add number suffix
    int counter = 2;
    while (projectNameExists(name + " " + std::to_string(counter))) {
        counter++;
    }

    return name + " " + std::to_string(counter);
}

void ProjectManager::sortProjects(SortOrder order) {
    currentSortOrder = order;

    switch (order) {
        case SortOrder::ByDateModified:
            std::sort(cachedProjects.begin(), cachedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.modifiedDate > b.modifiedDate; // Most recent first
                });
            break;

        case SortOrder::ByDateCreated:
            std::sort(cachedProjects.begin(), cachedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.createdDate > b.createdDate; // Most recent first
                });
            break;

        case SortOrder::ByName:
            std::sort(cachedProjects.begin(), cachedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.name < b.name; // Alphabetical
                });
            break;
    }
}

void ProjectManager::sortTrashedProjects(SortOrder order) {
    currentTrashSortOrder = order;

    switch (order) {
        case SortOrder::ByDateModified:
            // For trash, "modified" means deleted date (most relevant)
            std::sort(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.deletedDate > b.deletedDate; // Most recently deleted first
                });
            break;

        case SortOrder::ByDateCreated:
            std::sort(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.createdDate > b.createdDate; // Most recent first
                });
            break;

        case SortOrder::ByName:
            std::sort(cachedTrashedProjects.begin(), cachedTrashedProjects.end(),
                [](const Project& a, const Project& b) {
                    return a.name < b.name; // Alphabetical
                });
            break;
    }
}
