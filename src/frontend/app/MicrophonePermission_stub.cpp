#include "app/MicrophonePermission.h"

// Non-Apple (Windows/Linux) implementation of the mic-permission gate.
//
// macOS uses MicrophonePermission.mm (AVFoundation) to drive the per-app system
// prompt. Windows 10/11 have no equivalent per-app request API — microphone access
// is governed by the OS privacy settings, and PortAudio opens the capture device
// directly. There is nothing to prompt for here, so grant unconditionally; the
// caller (AudioRecorder) then proceeds to open the device as usual.
//
// This file is compiled only when NOT building for Apple (see CMakeLists.txt: the
// .mm glob is Apple-only and this stub is dropped from the Apple source list).
namespace MicrophonePermission {
bool requestAccess() { return true; }
}
