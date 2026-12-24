#include <MobileKeyBag/MobileKeyBag.h>
#include <stdio.h>

int MKBKeyBagCreateWithData(CFDataRef keybagBlob, MKBKeyBagHandleRef* newHandle) {
	fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
	return -1;
};

int MKBKeyBagGetAKSHandle(MKBKeyBagHandleRef keybag, int32_t* handle) {
	fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
	return -1;
};

int MKBKeyBagUnlock(MKBKeyBagHandleRef keybag, CFDataRef passcode) {
	fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
	return -1;
};
