/*
 * darwin_media.h - a FreeBSD interface media word in Darwin's encoding (net/if_media.h of both systems).
 *
 * The type, the shared subtypes, the instance and the global options are the same bits. The Ethernet and
 * 802.11 subtypes are not: 10Gbase-T is 26 on the host and 21 on Darwin, 26 on Darwin is 10Gbase-KX4. The high
 * bits of an extended Ethernet subtype are kept elsewhere too, 0x7800 on the host and 0xf0000 on Darwin.
 * media-words-check.sh compares every name of the two headers with what this file answers.
 */
#ifndef DARWIN_MEDIA_H
#define DARWIN_MEDIA_H

#include <stdint.h>
#include <net/if_media.h>

#define DARWIN_IFM_TMASK      0x000f001f
#define DARWIN_IFM_X(n)       (((n) & 0x1f) | (((n) & 0x1e0) << 11))
#define DARWIN_IFM_OTHER      31
#define DARWIN_IFM_ETHER_LAST 117   /* IFM_400G_AUI8, the last one Darwin names */

/* purpose: the subtype of a host Ethernet word. The numbers not listed are the same on both; what Darwin has
 * no name for is IFM_OTHER. */
static inline uint32_t
darwin_ether_subtype(uint32_t host)
{
    uint32_t n;

    switch (host & (IFM_TMASK | IFM_ETH_XTYPE)) {
    case IFM_10G_LR:          n = 19; break;
    case IFM_10G_SR:          n = 18; break;
    case IFM_2500_SX:         n = 32; break;
    case IFM_10G_TWINAX:      n = 33; break;
    case IFM_10G_TWINAX_LONG: n = 34; break;
    case IFM_10G_LRM:         n = 35; break;
    case IFM_UNKNOWN:         n = DARWIN_IFM_OTHER; break;
    case IFM_10G_T:           n = 21; break;
    case IFM_40G_CR4:         n = 37; break;
    case IFM_40G_SR4:         n = 38; break;
    case IFM_40G_LR4:         n = 44; break;
    case IFM_1000_KX:         n = 25; break;
    case IFM_10G_KX4:         n = 26; break;
    case IFM_10G_KR:          n = 27; break;
    case IFM_10G_CR1:         n = 28; break;
    case IFM_20G_KR2:         n = 30; break;
    case IFM_2500_T:          n = 22; break;
    case IFM_5000_T:          n = 23; break;
    case IFM_1000_CX_SGMII:   n = 24; break;
    case IFM_10G_ER:          n = 29; break;
    default:
        n = (host & IFM_TMASK) | ((host & IFM_ETH_XTYPE) >> IFM_ETH_XSHIFT);
        if (n > DARWIN_IFM_ETHER_LAST)
            n = DARWIN_IFM_OTHER;
        break;
    }
    return DARWIN_IFM_X(n);
}

/* purpose: the subtype of a host 802.11 word. Darwin names the rates up to DS22 only; any other rate is
 * IFM_AUTO, which says nothing about the rate. */
static inline uint32_t
darwin_wifi_subtype(uint32_t host)
{
    switch (host & IFM_TMASK) {
    case IFM_IEEE80211_FH1:  return 3;
    case IFM_IEEE80211_FH2:  return 4;
    case IFM_IEEE80211_DS2:  return 5;
    case IFM_IEEE80211_DS5:  return 6;
    case IFM_IEEE80211_DS11: return 7;
    case IFM_IEEE80211_DS1:  return 8;
    case IFM_IEEE80211_DS22: return 9;
    case IFM_MANUAL:         return IFM_MANUAL;
    case IFM_NONE:           return IFM_NONE;
    default:                 return IFM_AUTO;
    }
}

/* START_DARWIN_MEDIA_WORD
 * input:    a media word of the host.
 * output:   the same word for the guest. An option Darwin does not have is dropped, a pause direction becomes
 *           IFM_FLOW; a type Darwin does not have keeps only the subtypes every type shares.
 */
static inline int32_t
darwin_media_word(int32_t word)
{
    uint32_t host = (uint32_t)word;
    uint32_t out = host & (IFM_NMASK | IFM_IMASK | IFM_FDX | IFM_HDX | IFM_FLOW | IFM_FLAG0 | IFM_FLAG1 |
                           IFM_FLAG2 | IFM_LOOP);

    switch (IFM_TYPE(host)) {
    case IFM_ETHER:
        out |= darwin_ether_subtype(host);
        if (host & (IFM_ETH_RXPAUSE | IFM_ETH_TXPAUSE))
            out |= IFM_FLOW;
        break;
    case IFM_IEEE80211:
        out |= darwin_wifi_subtype(host) | (host & IFM_IEEE80211_ADHOC);
        break;
    default:
        if ((host & IFM_TMASK) <= IFM_NONE)
            out |= host & IFM_TMASK;
        break;
    }
    return (int32_t)out;
}
/* END_DARWIN_MEDIA_WORD */

/* purpose: a word for a program that knows the first 31 Ethernet subtypes only, as XNU's compat_media(). */
static inline int32_t
darwin_media_compat(int32_t word)
{
    if (IFM_TYPE(word) == IFM_ETHER && (word & DARWIN_IFM_TMASK) > DARWIN_IFM_OTHER)
        word = (word & ~DARWIN_IFM_TMASK) | DARWIN_IFM_OTHER;
    return word;
}
#endif
