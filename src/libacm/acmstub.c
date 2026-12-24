#include <ACMLib.h>
#include <stdio.h>

ACMContextRef ACMContextCreateWithExternalForm(const void *externalForm, size_t dataLength) {
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return NULL;
}

ACMStatus ACMContextDelete(ACMContextRef context, bool destroyContext) {
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return -1;
}

ACMStatus ACMContextRemovePassphraseCredentialsByPurposeAndScope(const ACMContextRef context, ACMPassphrasePurpose purpose, ACMScope scope) {
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return -1;
}
