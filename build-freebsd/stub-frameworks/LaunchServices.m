/* Minimal LaunchServices stub — exports symbols needed by AppKit link. */

#include <stdint.h>

int32_t LSFindApplicationForInfo(int32_t creatorType, void *bundleName,
    void *fileName, void **outCreatorOrBundleID, void *outUrl)
{
    if (outCreatorOrBundleID) *outCreatorOrBundleID = 0;
    return -10810; /* LSERR_applicationNotFound */
}
