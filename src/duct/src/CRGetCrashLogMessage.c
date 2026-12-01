#ifdef DARLING_CR_HAS_EXTERNAL_DEFS
const char* CRGetCrashLogMessage(void)
{
	return 0;
}

void CRSetCrashLogMessage(const char* msg)
{
	(void)msg;
}

void CRSetCrashLogMessage2(const char* path)
{
	(void)path;
}
#endif
