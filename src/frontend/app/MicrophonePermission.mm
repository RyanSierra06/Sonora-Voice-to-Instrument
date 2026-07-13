#include "app/MicrophonePermission.h"

#if defined(__APPLE__)
#import <AVFoundation/AVFoundation.h>
#include <dispatch/dispatch.h>
#endif

namespace MicrophonePermission {

bool requestAccess() {
#if defined(__APPLE__)
    AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (status == AVAuthorizationStatusAuthorized) {
        return true;
    }
    if (status == AVAuthorizationStatusDenied || status == AVAuthorizationStatusRestricted) {
        return false;
    }

    __block bool granted = false;
    dispatch_semaphore_t semaphore = dispatch_semaphore_create(0);
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL didGrant) {
        granted = didGrant;
        dispatch_semaphore_signal(semaphore);
    }];
    dispatch_semaphore_wait(semaphore, DISPATCH_TIME_FOREVER);
    return granted;
#else
    return true;
#endif
}

}
