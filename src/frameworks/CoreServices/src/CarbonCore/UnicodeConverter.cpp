#include <CoreServices/UnicodeConverter.h>
#include <CarbonCore/TextCommon.h>
#include <cstdio>

OSStatus CreateTextToUnicodeInfo(ConstUnicodeMappingPtr iUnicodeMapping, TextToUnicodeInfo *oTextToUnicodeInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus CreateTextToUnicodeInfoByEncoding(TextEncoding iEncoding, TextToUnicodeInfo *oTextToUnicodeInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus CreateUnicodeToTextInfo(ConstUnicodeMappingPtr iUnicodeMapping, UnicodeToTextInfo *oUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);

    fprintf(stderr, "Encoding: %02x, other encoding: %02x, version: %02x\n",
            iUnicodeMapping->unicodeEncoding,
            iUnicodeMapping->otherEncoding,
            iUnicodeMapping->mappingVersion);

    return 0;
}

OSStatus CreateUnicodeToTextInfoByEncoding(TextEncoding iEncoding, UnicodeToTextInfo *oUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus CreateUnicodeToTextRunInfo(ItemCount iNumberOfMappings,
                                    const UnicodeMapping iUnicodeMappings[],
                                    UnicodeToTextRunInfo * oUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus CreateUnicodeToTextRunInfoByEncoding(ItemCount iNumberOfEncodings,
                                              const TextEncoding iEncodings[],
                                              UnicodeToTextRunInfo *oUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus CreateUnicodeToTextRunInfoByScriptCode(ItemCount iNumberOfScriptCodes,
                                                const ScriptCode iScripts[],
                                                UnicodeToTextRunInfo *oUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus ChangeTextToUnicodeInfo(TextToUnicodeInfo ioTextToUnicodeInfo, ConstUnicodeMappingPtr iUnicodeMapping)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus ChangeUnicodeToTextInfo(UnicodeToTextInfo ioUnicodeToTextInfo, ConstUnicodeMappingPtr iUnicodeMapping)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus DisposeTextToUnicodeInfo(TextToUnicodeInfo *ioTextToUnicodeInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus DisposeUnicodeToTextInfo(UnicodeToTextInfo *ioUnicodeToTextInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus DisposeUnicodeToTextRunInfo(UnicodeToTextRunInfo * ioUnicodeToTextRunInfo)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus ConvertFromTextToUnicode(TextToUnicodeInfo iTextToUnicodeInfo,
                                  ByteCount iSourceLen,
                                  ConstLogicalAddress iSourceStr,
                                  OptionBits iControlFlags,
                                  ItemCount iOffsetCount,
                                  const ByteOffset iOffsetArray[],
                                  ItemCount *oOffsetCount,
                                  ByteOffset oOffsetArray[],
                                  ByteCount iOutputBufLen,
                                  ByteCount *oSourceRead,
                                  ByteCount *oUnicodeLen,
                                  UniChar oUnicodeStr[])
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}

OSStatus ConvertFromUnicodeToText(UnicodeToTextInfo iUnicodeToTextInfo,
                                  ByteCount iUnicodeLen,
                                  const UniChar iUnicodeStr[],
                                  OptionBits iControlFlags,
                                  ItemCount iOffsetCount,
                                  const ByteOffset iOffsetArray[],
                                  ItemCount *oOffsetCount,
                                  ByteOffset oOffsetArray[],
                                  ByteCount iOutputBufLen,
                                  ByteCount *oInputRead,
                                  ByteCount *oOutputLen,
                                  LogicalAddress oOutputStr)
{
    fprintf(stderr, "STUB %s\n", __PRETTY_FUNCTION__);
    return 0;
}
